/*
    Copyright (C) 2026 Ajai Sehgal

    This library is free software; you can redistribute it and/or
    modify it under the terms of the GNU Lesser General Public
    License as published by the Free Software Foundation; either
    version 2.1 of the License, or (at your option) any later version.

    This library is distributed in the hope that it will be useful,
    but WITHOUT ANY WARRANTY; without even the implied warranty of
    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
    Lesser General Public License for more details.

    You should have received a copy of the GNU Lesser General Public
    License along with this library; if not, write to the Free Software
    Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301  USA
*/

#include "atcl_settings_file.h"

#include <algorithm>

namespace atcl
{
namespace
{

constexpr char kFileTitle[] = "% Maestro saved settings file.";

bool startsWith(std::string_view text, std::string_view prefix)
{
    return text.substr(0, prefix.size()) == prefix;
}

/* ';' ends a command and '!' starts one. 0x1E is the squared sign the controller puts on accelerations. */
bool sendable(unsigned char c)
{
    return (c >= 0x20 && c <= 0x7E && c != ';' && c != '!') || c == 0x1E;
}

} // namespace

const FileSetting *findFileSetting(std::string_view set)
{
    for (const FileSetting &entry : kFileSettings)
    {
        if (set == entry.set)
            return &entry;
    }
    return nullptr;
}

std::string fileGetter(std::string_view set)
{
    std::string get(set);
    if (get.size() > 1)
        get[1] = get[1] == 'S' ? 'G' : static_cast<char>(get[1] - 'A' + 'a');
    return get;
}

ParsedFile parseSettingsFile(std::string_view text, bool pointingOnly)
{
    ParsedFile out;
    bool telescope = true;
    int number = 0;
    std::size_t pos = 0;
    while (pos < text.size() && out.error.empty())
    {
        const std::size_t end = std::min(text.find('\n', pos), text.size());
        std::string_view line = text.substr(pos, end - pos);
        pos = end + 1;
        ++number;

        const std::size_t first = line.find_first_not_of(" \t\r");
        if (first == std::string_view::npos)
            continue;
        line.remove_prefix(first);
        if (startsWith(line, "## Software"))
            break; /* Maestro's own Windows preferences follow */
        if (line[0] == '%' || startsWith(line, "##") || startsWith(line, "!!"))
            continue;
        if (startsWith(line, "-- "))
        {
            telescope = startsWith(line, "-- Telescope");
            continue;
        }
        if (!telescope)
            continue; /* dome, focuser, and rotator are other controllers */

        const std::string where = "Line " + std::to_string(number) + ": ";
        std::string set(line.substr(0, 4));
        if (findFileSetting(set) == nullptr)
        {
            for (char &c : set)
            {
                if (c < 0x21 || c > 0x7E)
                    c = '?';
            }
            out.error = where + "'" + set + "' is not a setting.";
            break;
        }
        if (pointingOnly && !isPointingSetting(set))
        {
            out.error = where + set + " is not a pointing parameter.";
            break;
        }
        std::string_view value = line.substr(4);
        value = value.substr(0, value.rfind(" -- "));
        while (!value.empty() && (value.back() == ' ' || value.back() == '\r'))
            value.remove_suffix(1);
        if (value.empty() || value.size() > 64 ||
                !std::all_of(value.begin(), value.end(), [](char c)
    {
        return sendable(static_cast<unsigned char>(c));
        }))
        {
            out.error = where + set + " has a value that cannot be sent.";
            break;
        }
        if (std::any_of(out.lines.begin(), out.lines.end(), [&set](const FileLine & seen)
    {
        return seen.set == set;
    }))
        {
            out.error = where + set + " is in the file twice.";
            break;
        }
        out.lines.push_back({set, std::string(value)});
    }
    if (out.error.empty() && out.lines.empty())
        out.error = "The file has no settings in its Telescope section.";
    if (!out.error.empty())
        out.lines.clear();
    return out;
}

std::string formatSettingsFile(const FileHeader &header, const std::vector<FileLine> &lines)
{
    /* Maestro writes CRLF. */
    std::string out;
    auto add = [&out](const std::string & line)
    {
        out += line + "\r\n";
    };
    add(kFileTitle);
    add("% Written by the INDI driver indi_atcs_telescope in Maestro's format.");
    add("% DO NOT modify the contents of this file...");
    add("%  unpredictable operation of Maestro and/or the hardware controllers could result.");
    add("");
    add("% Local PC date & time: " + header.when);
    add("");
    add("## Hardware Settings ##");
    add("");
    add("-- Telescope --");
    add("");
    add("% ATCS model: " + header.model);
    add("% ATCS firmware version: " + header.firmware);
    add("% DSP firmware version: " + header.dsp);
    add("% Device serial number: " + header.serial);
    add("");
    for (const FileLine &line : lines)
    {
        const FileSetting *entry = findFileSetting(line.set);
        add(line.set + line.value + " -- " + (entry != nullptr ? entry->name : ""));
    }
    for (const char *device :
            {"Dome", "Focuser", "Rotator"
            })
    {
        add("");
        add(std::string("-- ") + device + " --");
        add("");
        add(std::string("\t!! ") + device + " controller not connected !!");
    }
    add("");
    add("");
    add("## Software Settings ##");
    add("");
    return out;
}

bool looksLikeSettingsFile(std::string_view text)
{
    return text.substr(0, 300).find(kFileTitle) != std::string_view::npos;
}

LoadResult applySettings(const std::vector<FileLine> &lines, const ReadSetting &read, const WriteSetting &write)
{
    struct Item
    {
        const FileLine *line;
        std::string before;
        bool known;
    };
    std::vector<Item> pending;
    for (const FileLine &line : lines)
    {
        Item item{&line, {}, false};
        item.known = read(fileGetter(line.set), item.before);
        if (!item.known || item.before != line.value)
            pending.push_back(item);
    }

    LoadResult result;
    std::vector<Item> sent;
    for (int pass = 0; pass < 2 && !pending.empty(); ++pass)
    {
        std::vector<Item> refused;
        for (const Item &item : pending)
        {
            const WriteOutcome outcome = write(item.line->set, item.line->value);
            if (outcome == WriteOutcome::Stop)
            {
                result.stopped = true;
                for (const Item &done : sent)
                    result.changed.push_back(done.line->set);
                result.changed.push_back(item.line->set);
                return result;
            }
            if (outcome == WriteOutcome::Ok)
                sent.push_back(item);
            else
                refused.push_back(item);
        }
        const bool progress = refused.size() < pending.size();
        pending = refused;
        if (!progress)
            break;
    }

    if (!pending.empty())
    {
        for (auto it = sent.rbegin(); it != sent.rend(); ++it)
        {
            if (it->known)
                write(it->line->set, it->before);
        }
        for (const Item &item : pending)
            result.rejected.push_back(item.line->set);
        return result;
    }
    result.ok = true;
    for (const Item &item : sent)
        result.changed.push_back(item.line->set);
    return result;
}

} // namespace atcl
