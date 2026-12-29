#pragma once

#include "common.hpp"
#include <tuff/core/nbt.hpp>
#include <algorithm>
#include <cctype>
#include <charconv>
#include <set>

namespace tuff::carpet::menu {

struct Info {
  std::string description;
  std::vector<std::string> tags, options{};
};

// One system chat component per line. Only navigation runs a command directly.
class Line {
  using Tag = nbt::Tag;
  std::vector<Tag> parts;
  std::string plain;

public:
  Line &add(const std::string &text, std::string_view color = "white",
            bool bold = false, bool underline = false) {
    plain += text;
    auto &part = parts.emplace_back(Tag::makeCompound());
    part.put("text", Tag::makeString(text));
    part.put("color", Tag::makeString(color));
    if (bold)
      part.put("bold", Tag::makeByte(1));
    if (underline)
      part.put("underlined", Tag::makeByte(1));
    return *this;
  }

  Line &link(const std::string &command, const std::string &hint,
             bool suggest = false, std::string_view color = "gray") {
    auto click = Tag::makeCompound();
    click.put("action", Tag::makeString(suggest ? "suggest_command" : "run_command"));
    click.put("command", Tag::makeString("/carpet " + command));
    parts.back().put("click_event", std::move(click));
    auto tooltip = Tag::makeCompound();
    tooltip.put("text", Tag::makeString(hint));
    tooltip.put("color", Tag::makeString(color));
    auto hover = Tag::makeCompound();
    hover.put("action", Tag::makeString("show_text"));
    hover.put("value", std::move(tooltip));
    parts.back().put("hover_event", std::move(hover));
    return *this;
  }

  void send(Source &src) {
    if (src.silent)
      return;
    auto root = Tag::makeCompound();
    root.put("text", Tag::makeString());
    if (!parts.empty())
      root.put("extra", Tag::makeList(10, std::move(parts)));
    src.messages.push_back({std::move(plain), {}, false, false,
                            std::make_shared<Tag>(std::move(root))});
  }
};

inline std::string display(const std::string &tag) {
  return tag == "tnt" ? "TNT" : tag;
}

inline void categories(Source &src, const std::vector<std::string> &tags, bool home) {
  Line line;
  line.add(home ? "Browse categories:\n" : "Tags: ");
  for (size_t i = 0; i < tags.size(); ++i) {
    if (i)
      line.add(home ? " " : ", ");
    const auto &tag = tags[i];
    const auto name = display(tag);
    line.add("[" + name + "]", "aqua").link("list " + tag,
        "list all " + name + (tag == name ? "" : " (" + tag + ")") + " settings");
  }
  line.send(src);
}

inline std::string lower(std::string s) {
  for (char &c : s)
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return s;
}

inline bool matches(const auto &rule, const std::string &query) {
  auto term = lower(query);
  if (lower(rule.key).find(term) != std::string::npos ||
      std::ranges::find(rule.info.tags, query) != rule.info.tags.end())
    return true;
  auto words = lower(rule.info.description);
  for (char &c : words)
    if (!std::isalnum(static_cast<unsigned char>(c)) && c != '_')
      c = ' ';
  return (" " + words + " ").find(" " + term + " ") != std::string::npos;
}

inline void options(Line &line, const auto &rule, const std::string &value,
                    bool compact, bool editable) {
  auto choices = rule.info.options;
  if (compact && std::ranges::find(choices, value) == choices.end())
    choices.push_back(value);
  for (size_t i = 0; i < choices.size(); ++i) {
    if (i)
      line.add(" ");
    const auto &option = choices[i];
    const bool selected = value == option;
    const bool initial = rule.initial == option;
    auto color = value == rule.initial ? "gray" : initial ? "dark_green" : "yellow";
    line.add(compact ? "[" + option + "]" : option, color, selected && initial, selected);
    if (editable && !selected)
      line.link(rule.key + " " + option, "Switch to " + option + (initial ? " (default)" : ""), true);
  }
}

inline void row(Source &src, const auto &rule, const std::string &value, bool editable) {
  Line line;
  line.add("- " + rule.key + " ").link(rule.key, rule.info.description, false, "yellow");
  options(line, rule, value, true, editable);
  line.send(src);
}

inline void detail(Source &src, const auto &rule, bool editable) {
  Line{}.send(src);
  Line{}.add(rule.key, "white", true).link(rule.key, "refresh").send(src);
  Line{}.add(rule.info.description).send(src);
  categories(src, rule.info.tags, false);
  auto value = rule.read();
  double number = 0;
  if (rule.numeric)
    std::from_chars(value.data(), value.data() + value.size(), number);
  bool active = number > 0 || (rule.boolean && value == "true");
  Line{}.add("current value: ")
      .add(value + (value == rule.initial ? " (default value)" : " (modified value)"),
           active ? "green" : "dark_red", true).send(src);
  Line line;
  line.add("Options: ").add("[ ", "yellow");
  options(line, rule, value, false, editable);
  line.add(" ]", "yellow").send(src);
}
} // namespace tuff::carpet::menu
