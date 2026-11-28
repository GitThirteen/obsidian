module;
#include <native/macros.h>
#include <fstream>
#include <sstream>

// ===================== //
//  UTILS - YAML MODULE  //
// ===================== //

export module Obsidian.Utils.Yaml;

import std;
import Obsidian.Core.Result;

EXPORT(obsidian, yaml)

enum class NodeType { Null, String, Number, Boolean, Array, Object };

struct Node
{
    NodeType type = NodeType::Null;
    std::string string_val;
    double num_val = 0.0;
    bool bool_val = false;
    std::vector<Node> array_val;
    std::unordered_map<std::string, Node> object_val;

    auto as_string() const -> std::string { return string_val; }
    auto as_int() const -> int { return static_cast<int>(num_val); }
    auto as_float() const -> float { return static_cast<float>(num_val); }
    auto as_bool() const -> bool { return bool_val; }

    auto operator[](std::string_view key) const -> const Node&
    {
        static Node null_node;
        auto it = object_val.find(std::string(key));
        return (it != object_val.end()) ? it->second : null_node;
    }

    auto operator[](size_t index) const -> const Node&
    {
        static Node null_node;
        return (index < array_val.size()) ? array_val[index] : null_node;
    }

    auto has(std::string_view key) const -> bool
    {
        return object_val.contains(std::string(key));
    }
};

auto parse_value(std::string_view value) -> Node;

namespace detail
{
    auto trim(std::string_view sv) -> std::string_view
    {
        const auto start = sv.find_first_not_of(" \n\r\t");
        if (start == std::string_view::npos) return {};
        const auto end = sv.find_last_not_of(" \n\r\t");
        return sv.substr(start, end - start + 1);
    }

    auto strip_comment(std::string_view line) -> std::string_view
    {
        bool in_single = false;
        bool in_double = false;

        for (std::size_t i = 0; i < line.size(); ++i)
        {
            const char c = line[i];
            if (c == '\\' && in_double && i + 1 < line.size())
            {
                ++i;
                continue;
            }
            if (c == '\'' && !in_double) in_single = !in_single;
            else if (c == '"' && !in_single) in_double = !in_double;
            else if (c == '#' && !in_single && !in_double)
            {
                if (i == 0 || line[i - 1] == ' ' || line[i - 1] == '\t')
                {
                    line = line.substr(0, i);
                    break;
                }
            }
        }

        const auto end = line.find_last_not_of(" \n\r\t");
        if (end == std::string_view::npos) return {};
        return line.substr(0, end + 1);
    }

    auto find_key_colon(std::string_view sv) -> std::size_t
    {
        bool in_single = false;
        bool in_double = false;

        for (std::size_t i = 0; i < sv.size(); ++i)
        {
            const char c = sv[i];
            if (c == '\\' && in_double && i + 1 < sv.size())
            {
                ++i;
                continue;
            }
            if (c == '\'' && !in_double) in_single = !in_single;
            else if (c == '"' && !in_single) in_double = !in_double;
            else if (c == ':' && !in_single && !in_double)
            {
                if (i + 1 == sv.size() || sv[i + 1] == ' ' || sv[i + 1] == '\t')
                {
                    return i;
                }
            }
        }

        return std::string_view::npos;
    }

    auto insert_key_value(Node& obj, std::string_view kv, int indent, std::vector<std::pair<int, Node*>>& stack) -> bool
    {
        const auto colon_pos = find_key_colon(kv);
        if (colon_pos == std::string_view::npos) return false;

        const auto key = trim(kv.substr(0, colon_pos));
        const auto val_str = trim(kv.substr(colon_pos + 1));

        if (obj.type != NodeType::Object) obj.type = NodeType::Object;

        auto& slot = obj.object_val[std::string(key)];
        if (val_str.empty())
        {
            slot = Node{ NodeType::Object };
            stack.push_back({ indent, &slot });
        }
        else
        {
            slot = parse_value(val_str);
        }

        return true;
    }
}

auto parse(std::string_view yaml_content) -> Result<Node>
{
    Node root{ NodeType::Object };
    std::vector<std::pair<int, Node*>> stack;
    stack.push_back({ -1, &root });

    std::istringstream stream{ std::string(yaml_content) };
    std::string raw_line;

    while (std::getline(stream, raw_line))
    {
        const auto line = detail::strip_comment(raw_line);
        if (line.empty()) continue;

        int indent = 0;
        while (indent < static_cast<int>(line.size()) && line[indent] == ' ') indent++;
        const auto content = line.substr(indent);

        const bool is_seq_item = content == "-" || content.starts_with("- ");

        while (stack.size() > 1 && stack.back().first >= indent)
        {
            if (is_seq_item && stack.back().first == indent)
            {
                const Node* top = stack.back().second;
                if (top->type == NodeType::Array || (top->type == NodeType::Object && top->object_val.empty()))
                {
                    break;
                }
            }
            stack.pop_back();
        }

        Node* parent = stack.back().second;

        if (is_seq_item)
        {
            if (parent->type != NodeType::Array) parent->type = NodeType::Array;
            const auto val_str = (content.size() > 1) ? detail::trim(content.substr(1)) : std::string_view{};

            if (val_str.empty())
            {
                parent->array_val.push_back(Node{ NodeType::Object });
                stack.push_back({ indent, &parent->array_val.back() });
            }
            else if (!val_str.starts_with('{') && !val_str.starts_with('[') && detail::find_key_colon(val_str) != std::string_view::npos)
            {
                parent->array_val.push_back(Node{ NodeType::Object });
                Node& item = parent->array_val.back();
                stack.push_back({ indent, &item });
                detail::insert_key_value(item, val_str, indent + 1, stack);
            }
            else
            {
                parent->array_val.push_back(parse_value(val_str));
            }

            continue;
        }

        detail::insert_key_value(*parent, content, indent, stack);
    }

    return root;
}

auto parse_value(std::string_view v) -> Node
{
    v = detail::trim(v);

    if (v.size() >= 2 && ((v.starts_with('"') && v.ends_with('"')) || (v.starts_with('\'') && v.ends_with('\''))))
    {
        return Node{ NodeType::String, std::string(v.substr(1, v.size() - 2)) };
    }

    if (v == "true" || v == "false")
    {
        return Node{ NodeType::Boolean, "", 0.0, v == "true" };
    }

    if (v.starts_with('{') && v.ends_with('}'))
    {
        Node obj{ NodeType::Object };
        const auto inner = detail::trim(v.substr(1, v.size() - 2));
        if (inner.empty()) return obj;

        std::istringstream ss{ std::string(inner) };
        std::string entry;
        while (std::getline(ss, entry, ','))
        {
            const auto kv = detail::trim(entry);
            const auto colon = detail::find_key_colon(kv);
            if (colon == std::string_view::npos) continue;
            const auto key = detail::trim(kv.substr(0, colon));
            const auto val = detail::trim(kv.substr(colon + 1));
            obj.object_val[std::string(key)] = parse_value(val);
        }

        return obj;
    }

    if (v.starts_with('[') && v.ends_with(']'))
    {
        Node arr{ NodeType::Array };
        const auto inner = detail::trim(v.substr(1, v.size() - 2));
        if (inner.empty()) return arr;

        std::istringstream ss{ std::string(inner) };
        std::string item;

        while (std::getline(ss, item, ','))
        {
            arr.array_val.push_back(parse_value(item));
        }

        return arr;
    }

    try
    {
        size_t idx;
        double num = std::stod(std::string(v), &idx);
        if (idx == v.size()) return Node{ NodeType::Number, "", num };
    }
    catch (...) {}

    return Node{ NodeType::String, std::string(v) };
}

auto parse_file(std::string_view filepath) -> Result<Node>
{
    std::ifstream file{ std::string(filepath) };
    if (!file.is_open())
    {
        return std::unexpected(std::format("Failed to open YAML config: {}", filepath));
    }

    std::stringstream buffer;
    buffer << file.rdbuf();
    return parse(buffer.str());
}

EXPORT_END