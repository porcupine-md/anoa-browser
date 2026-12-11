// Copyright (c) 2026 Eka Tresna Irawan <anak10thn@gmail.com>. MIT License.
//
// The command surface declared once as data (from anoa-browser src/mcp/mcp_tools.cpp).

#include "mcp.hpp"

namespace {

json prop(const std::string& type, const std::string& d) { return {{"type", type}, {"description", d}}; }
json enumProp(std::vector<std::string> values, const std::string& d) { json o = prop("string", d); o["enum"] = values; return o; }
json arrayProp(const std::string& item, const std::string& d) { json o = prop("array", d); o["items"] = {{"type", item}}; return o; }
json withDefault(json o, const std::string& v) { o["default"] = v; return o; }
json schema(std::vector<std::pair<std::string, json>> props, std::vector<std::string> required = {}) {
    json p = json::object();
    for (auto& [k, v] : props) p[k] = v;
    json s = {{"type", "object"}, {"properties", p}};
    if (!required.empty()) s["required"] = required;
    return s;
}
json targetProp() { return prop("string", "A ref from snapshot (@e2), or any CSS selector."); }
json jsonProp() { return prop("boolean", "Return machine-readable JSON instead of text."); }

std::vector<McpTool> build() {
    std::vector<McpTool> t;
    using Flags = std::vector<std::pair<std::string, std::string>>;
    auto add = [&](std::string name, std::string verb, std::string desc, json sch, std::vector<std::string> pos = {},
                   std::vector<std::string> fixed = {}, Flags flags = {}) {
        t.push_back({std::move(name), std::move(verb), std::move(desc), std::move(sch), std::move(pos), std::move(fixed), std::move(flags)});
    };
    const Flags jsonFlag = {{"json", "--json"}};

    // navigate
    add("browser_open", "open", "Navigate the tab to a URL and wait for it to load. The scheme is optional: example.com works.",
        schema({{"url", prop("string", "Where to go.")}, {"json", jsonProp()}}, {"url"}), {"url"}, {}, jsonFlag);
    add("browser_back", "back", "Go back one entry in history.", schema({}));
    add("browser_forward", "forward", "Go forward one entry in history.", schema({}));
    add("browser_reload", "reload", "Reload the current page.", schema({}));
    add("browser_wait", "wait",
        "Wait for a condition. With no argument, waits for the load event. network_idle is the one for a single-page app, "
        "where the document never reloads so load returns immediately.",
        schema({{"selector", prop("string", "Wait for this CSS selector to appear.")},
                {"text", prop("string", "Wait for this text to appear on the page.")},
                {"url", prop("string", "Wait until the URL contains this.")},
                {"fn", prop("string", "Wait until this JavaScript expression is truthy.")},
                {"ms", prop("integer", "Wait this many milliseconds, unconditionally.")},
                {"state", enumProp({"hidden"}, "Wait for the selector to go away rather than appear.")},
                {"load", prop("boolean", "Wait for the load event.")},
                {"network_idle", prop("boolean", "Wait until no fetch or XHR is outstanding and none finished recently.")},
                {"network_idle_ms", prop("integer", "How long quiet counts as quiet, with network_idle. Default 500.")},
                {"download", prop("boolean", "Wait for downloads to finish. Returns at once when nothing is downloading.")},
                {"timeout", prop("integer", "Give up after this many milliseconds.")}}),
        {}, {},
        {{"selector", "--selector"}, {"text", "--text"}, {"url", "--url"}, {"fn", "--fn"}, {"ms", "--ms"}, {"state", "--state"},
         {"load", "--load"}, {"network_idle", "--network-idle"}, {"network_idle_ms", "--network-idle-ms"}, {"download", "--download"},
         {"timeout", "--timeout"}});

    // inspect
    add("browser_snapshot", "snapshot",
        "The page as an agent can act on it: headings, and interactive elements each carrying a ref like @e2 that later commands "
        "target. Refs survive between calls because they live on the DOM node.",
        schema({{"interactive", prop("boolean", "Interactive elements only, without the outline.")}, {"json", jsonProp()}}), {}, {},
        {{"interactive", "-i"}, {"json", "--json"}});
    add("browser_find", "find", "Locate elements by role, by visible text, or by selector.",
        schema({{"by", enumProp({"role", "text", "selector"}, "How to search.")}, {"value", prop("string", "The role, text or selector to look for.")},
                {"nth", prop("integer", "Return only the nth match, counting from 1.")}, {"json", jsonProp()}},
               {"by", "value"}),
        {"by", "value"}, {}, {{"nth", "--nth"}, {"json", "--json"}});
    add("browser_get", "get", "Read something off the page: its visible text, its HTML, an input's value, one attribute, the title or the url.",
        schema({{"what", enumProp({"text", "html", "value", "attr", "title", "url"}, "Which property to read.")}, {"target", targetProp()},
                {"name", prop("string", "The attribute name, when what is attr.")}, {"json", jsonProp()}},
               {"what"}),
        {"what", "target", "name"}, {}, jsonFlag);
    add("browser_eval", "eval", "Run JavaScript in the page and return the result. Promises are awaited.",
        schema({{"expression", prop("string", "The JavaScript to evaluate.")}}, {"expression"}), {"expression"});
    add("browser_status", "status", "Where the browser is: URL, title, and whether it is reachable.", schema({{"json", jsonProp()}}), {}, {}, jsonFlag);

    // interact
    add("browser_click", "click",
        "Click an element. The click is hit-tested: if something covers the target, that is reported rather than clicked through, "
        "so a button under a consent banner does not silently succeed.",
        schema({{"target", targetProp()}, {"json", jsonProp()}}, {"target"}), {"target"}, {}, jsonFlag);
    add("browser_fill", "fill", "Set an input's value and fire the events a page listens for.",
        schema({{"target", targetProp()}, {"text", prop("string", "What to put in it.")}, {"json", jsonProp()}}, {"target", "text"}),
        {"target", "text"}, {}, jsonFlag);
    add("browser_type", "type", "Type text at the keyboard wherever focus is.", schema({{"text", prop("string", "The text to type.")}}, {"text"}), {"text"});
    add("browser_press", "press", "Press one key, such as Enter, Tab, Escape or ArrowDown.", schema({{"key", prop("string", "The key name.")}}, {"key"}), {"key"});
    add("browser_scroll", "scroll", "Scroll the page. With nothing set, 400 pixels down.",
        schema({{"by", prop("integer", "Pixels to scroll; negative scrolls up.")}, {"up", prop("boolean", "Scroll 400 pixels up instead of down.")},
                {"top", prop("boolean", "Jump to the top.")}, {"bottom", prop("boolean", "Jump to the bottom.")}}),
        {}, {}, {{"by", "--by"}, {"up", "--up"}, {"top", "--top"}, {"bottom", "--bottom"}});
    add("browser_mouse", "mouse", "Raw mouse input, for drags and hovers that click cannot express.",
        schema({{"action", enumProp({"move", "down", "up", "wheel"}, "Which event to send.")}, {"x", prop("integer", "Logical pixels from the left.")},
                {"y", prop("integer", "Logical pixels from the top.")}, {"dy", prop("integer", "Wheel distance, for wheel; positive scrolls down.")}},
               {"action"}),
        {"action", "x", "y"}, {}, {{"dy", "--dy"}});
    add("browser_upload", "upload",
        "Put files into a file input and fire its change event. A file dialog has nobody to answer it, so this arms the input directly.",
        schema({{"target", targetProp()}, {"files", arrayProp("string", "Absolute paths to upload.")}, {"json", jsonProp()}}, {"target", "files"}),
        {"target", "files"}, {}, jsonFlag);

    // capture
    add("browser_screenshot", "screenshot", "Save a PNG of the page.",
        schema({{"path", prop("string", "Where to write it. Defaults to the working directory.")}, {"full", prop("boolean", "The whole page, not just the viewport.")}}),
        {"path"}, {}, {{"full", "--full"}});
    add("browser_pdf", "pdf", "Print the page to PDF.", schema({{"path", prop("string", "Where to write it.")}}), {"path"});

    // state
    add("browser_cookies", "cookies", "Read, set or clear cookies for the current origin.",
        schema({{"action", withDefault(enumProp({"list", "set", "clear"}, "What to do. Defaults to listing."), "list")},
                {"name", prop("string", "Cookie name, when setting.")}, {"value", prop("string", "Cookie value, when setting.")},
                {"url", prop("string", "Scope a set cookie to this URL instead of the page's.")}, {"json", jsonProp()}}),
        {"action", "name", "value"}, {}, {{"url", "--url"}, {"json", "--json"}});
    add("browser_cookies_import", "cookies",
        "Copy the user's sessions from a browser installed on this machine, so sites they are signed in to stay signed in here. "
        "Reads that browser's cookie store (macOS may ask once for Keychain access; Safari needs Full Disk Access) and reports "
        "how many cookies came over and why any were skipped.",
        schema({{"browser", enumProp({"chrome", "chromium", "edge", "brave", "firefox", "safari"}, "Which browser to import from.")},
                {"from_profile", prop("string", "A profile name or a path to a profile directory, instead of the browser's default profile.")},
                {"domain", prop("string", "Only cookies for this domain and its subdomains.")}, {"json", jsonProp()}},
               {"browser"}),
        {"browser"}, {"import"}, {{"from_profile", "--from-profile"}, {"domain", "--domain"}, {"json", "--json"}});
    add("browser_storage", "storage", "Read or change localStorage or sessionStorage.",
        schema({{"area", enumProp({"local", "session"}, "Which store.")},
                {"action", withDefault(enumProp({"get", "set", "remove", "clear"}, "What to do. Defaults to reading: one key when key is given, else all."), "get")},
                {"key", prop("string", "The key.")}, {"value", prop("string", "The value, when setting.")}, {"json", jsonProp()}},
               {"area"}),
        {"area", "action", "key", "value"}, {}, jsonFlag);
    add("browser_set", "set",
        "Emulate something about the device or the network. An override belongs to the tab and outlives this call, so a later "
        "screenshot sees it — and a tab left offline stays offline.",
        schema({{"what", enumProp({"viewport", "device", "geo", "offline", "headers", "media"}, "Which emulation to change.")},
                {"values", arrayProp("string", "Its arguments: viewport takes width and height; device a preset name; geo a latitude and "
                                               "longitude; offline on or off; headers a JSON object; media dark or light.")}},
               {"what"}),
        {"what", "values"});

    // tabs
    add("browser_tab", "tab",
        "Open, list, select or close tabs. Parallel work stays in its own tab, and a name given at creation works anywhere an id does.",
        schema({{"action", enumProp({"new", "list", "select", "close"}, "What to do.")},
                {"target", prop("string", "A URL for new, or a tab id or name for select and close.")},
                {"name", prop("string", "Name a new tab, so later calls can address it by name.")},
                {"isolated", prop("boolean", "Give the new tab its own cookie jar.")},
                {"profile", prop("string", "Give the new tab this named, persistent profile.")}, {"json", jsonProp()}},
               {"action"}),
        {"action", "target"}, {}, {{"name", "--name"}, {"isolated", "--isolated"}, {"profile", "--profile"}, {"json", "--json"}});

    // debug
    auto recorded = [&](std::string name, std::string verb, std::string desc, bool levels) {
        std::vector<std::pair<std::string, json>> props = {{"clear", prop("boolean", "Forget what has been recorded so far.")}, {"json", jsonProp()}};
        Flags flags = {{"clear", "--clear"}, {"json", "--json"}};
        if (levels) {
            props.push_back({"level", enumProp({"log", "info", "warn", "error", "debug"}, "Only this level.")});
            flags.push_back({"level", "--level"});
        }
        add(std::move(name), std::move(verb), std::move(desc), schema(props), {}, {}, flags);
    };
    recorded("browser_console", "console", "What the page logged. Recorded inside the page, so it covers what happened before this call.", true);
    recorded("browser_errors", "errors", "Uncaught exceptions and unhandled rejections.", false);
    recorded("browser_network", "network",
             "Every request the page made — the document, scripts, stylesheets and images as well as fetch and XHR. A status of '-' means "
             "the response disclosed none.",
             false);
    add("browser_downloads", "downloads", "State, path and bytes for everything the browser downloaded.", schema({{"json", jsonProp()}}), {}, {}, jsonFlag);

    // agents, and the way out
    add("browser_exec", "exec", "Run several commands against one connection, one per line. Stops at the first failure and names the line.",
        schema({{"script", prop("string", "The commands, newline separated.")}}, {"script"}));
    add("browser_skills", "skills", "The skill documents this binary carries: 'core' is the workflow, 'commands' the full reference.",
        schema({{"what", enumProp({"list", "core", "commands"}, "Which document. Defaults to listing them.")}}), {"what"});
    add("browser_view", "view",
        "The address of the live viewer for this browser: a web page where a person can watch the tab, click and type into it, "
        "and inspect it. Give it to the user when they should see or take over what the browser is doing.",
        schema({{"json", jsonProp()}}), {}, {}, jsonFlag);
    add("browser_handoff", "handoff",
        "Hand the browser to a person and wait: every viewer of the tab shows the message with a Done button, and this returns when "
        "they press it (or fails at the timeout). Use it for what an agent should not do itself — logging in, a CAPTCHA, confirming "
        "a payment. Give the user the browser_view address and what to do first, then call this.",
        schema({{"message", prop("string", "What the person should do, shown in the viewer.")},
                {"timeout", prop("integer", "Give up after this many milliseconds (default 300000).")}, {"json", jsonProp()}},
               {"message"}),
        {"message"}, {}, {{"timeout", "--timeout"}, {"json", "--json"}});
    add("browser_close", "close", "Stop the browser. Returns once the process is gone and the port is free.", schema({}));

    // --tab: not a flag in argv; the server attaches to the tab it names, as the CLI does.
    for (auto& tool : t) {
        if (tool.name == "browser_tab" || tool.name == "browser_skills" || tool.name == "browser_close") continue;
        tool.inputSchema["properties"]["tab"] = prop("string", "Act on this tab, by id or name. Defaults to the active tab.");
    }
    return t;
}

std::string argText(const json& v) {
    if (v.is_string()) return v.get<std::string>();
    if (v.is_number_integer()) return std::to_string(v.get<long long>());
    if (v.is_number()) { std::string s = v.dump(); return s; }
    if (v.is_boolean()) return v.get<bool>() ? "true" : "false";
    return v.dump();
}

}  // namespace

const std::vector<McpTool>& mcpTools() {
    static const std::vector<McpTool> tools = build();
    return tools;
}

const McpTool* mcpToolNamed(const std::string& name) {
    for (auto& t : mcpTools()) if (t.name == name) return &t;
    return nullptr;
}

bool mcpArgvFor(const McpTool& tool, const json& args, std::vector<std::string>* argv, std::string* error) {
    std::vector<std::string> out = tool.fixed;
    auto given = [&](const std::string& k) { return args.is_object() && args.contains(k) && !args[k].is_null(); };
    // Required first, so a missing one is reported as itself.
    for (auto& r : tool.inputSchema.value("required", json::array())) {
        if (!given(r.get<std::string>())) { if (error) *error = "missing required argument: " + r.get<std::string>(); return false; }
    }
    // Positionals keep their order and a gap ends the list, unless a later one is given and this one has a
    // default (otherwise every later argument would silently shift left).
    const json& props = tool.inputSchema["properties"];
    for (size_t i = 0; i < tool.positional.size(); i++) {
        const auto& key = tool.positional[i];
        json v = given(key) ? args[key] : json(nullptr);
        if (v.is_null()) {
            bool later = false;
            for (size_t j = i + 1; j < tool.positional.size(); j++) later = later || given(tool.positional[j]);
            if (!later || !props.contains(key) || !props[key].contains("default")) break;
            v = props[key]["default"];
        }
        if (v.is_array()) for (auto& item : v) out.push_back(argText(item));
        else out.push_back(argText(v));
    }
    for (auto& [prop, flag] : tool.flags) {
        if (!given(prop)) continue;
        const json& v = args[prop];
        if (v.is_boolean()) { if (v.get<bool>()) out.push_back(flag); }
        else { out.push_back(flag); out.push_back(argText(v)); }
    }
    if (argv) *argv = out;
    return true;
}
