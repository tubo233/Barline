#include "Cli.h"
#include "AgentUtil.h"
#include "Mcp.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <istream>
#include <limits>
#include <optional>
#include <ostream>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>

namespace bl
{

namespace
{

constexpr int kExitOk = 0;
constexpr int kExitOpFailed = 1;
constexpr int kExitUsage = 2;
constexpr int kExitUnreachable = 3;

void printShortHelp (std::ostream& out)
{
    out <<
        "Barline 命令行工具 (barline-cli)\n"
        "\n"
        "用法:\n"
        "  barline-cli                                        显示本帮助\n"
        "  barline-cli ops [--json]                           列出全部命令（或输出 JSON schema）\n"
        "  barline-cli help <命令>                            查看单个命令的参数说明\n"
        "  barline-cli status                                 检查 Barline 是否在运行及当前工程\n"
        "  barline-cli mcp [--file 工程] [--client 名称]       启动 stdio MCP 服务器\n"
        "  barline-cli <命令> [--参数 值]... [通用选项]         执行一条命令\n"
        "\n"
        "通用选项:\n"
        "  --file <路径>        指定 .barline 或 .mid 文件（若程序正打开此文件，则通过程序操作）\n"
        "  --client <名称>      指定 Agent 署名（也可设置 BARLINE_CLIENT）；省略则视为用户\n"
        "  --args <JSON|@文件|-> 传入 JSON 对象参数（可与 --参数 叠加，后者优先）\n"
        "  --pretty             美化输出 JSON\n"
        "  --text               对 get_notes 直接输出未转义的音符文本\n"
        "\n"
        "退出码: 0 成功，1 命令失败，2 用法错误，3 无法连接程序\n";
}

bool parseStrictInt64 (const std::string& s, std::int64_t& out)
{
    if (s.empty())
        return false;
    std::size_t i = 0;
    bool neg = false;
    if (s[0] == '-' || s[0] == '+')
    {
        neg = s[0] == '-';
        i = 1;
    }
    if (i >= s.size())
        return false;
    std::uint64_t mag = 0;
    const std::uint64_t limit = neg
        ? (static_cast<std::uint64_t> (std::numeric_limits<std::int64_t>::max()) + 1ULL)
        : static_cast<std::uint64_t> (std::numeric_limits<std::int64_t>::max());
    for (; i < s.size(); ++i)
    {
        const unsigned char c = static_cast<unsigned char> (s[i]);
        if (c < '0' || c > '9')
            return false;
        const std::uint64_t d = static_cast<std::uint64_t> (c - '0');
        if (mag > (limit - d) / 10ULL)
            return false;
        mag = mag * 10ULL + d;
    }
    if (neg)
    {
        if (mag == limit)
            out = std::numeric_limits<std::int64_t>::min();
        else
            out = -static_cast<std::int64_t> (mag);
    }
    else
    {
        out = static_cast<std::int64_t> (mag);
    }
    return true;
}

bool parseStrictDouble (const std::string& s, double& out)
{
    if (s.empty())
        return false;
    // Reject hex floats and leading/trailing spaces.
    if (std::isspace (static_cast<unsigned char> (s.front()))
        || std::isspace (static_cast<unsigned char> (s.back())))
        return false;
    char* end = nullptr;
    const double v = std::strtod (s.c_str(), &end);
    if (end != s.c_str() + s.size() || ! std::isfinite (v))
        return false;
    out = v;
    return true;
}

bool parseBoolWord (const std::string& s, bool& out)
{
    const std::string low = agent::toLowerAscii (s);
    if (low == "true" || low == "1" || low == "yes" || low == "on")
    {
        out = true;
        return true;
    }
    if (low == "false" || low == "0" || low == "no" || low == "off")
    {
        out = false;
        return true;
    }
    return false;
}

std::string readAllStream (std::istream& in)
{
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

bool schemaAllowsType (const Json& schema, const std::string& typeName)
{
    if (! schema.is_object() || ! schema.contains ("type"))
        return false;
    const auto& t = schema["type"];
    if (t.is_string())
        return t.get<std::string>() == typeName;
    if (t.is_array())
        return std::any_of (t.begin(), t.end(), [&] (const Json& e) { return e.is_string() && e.get<std::string>() == typeName; });
    return false;
}

std::string schemaTypeLabel (const Json& schema)
{
    if (! schema.is_object() || ! schema.contains ("type"))
        return "any";
    const auto& t = schema["type"];
    if (t.is_string())
        return t.get<std::string>();
    if (t.is_array())
    {
        std::string out;
        for (std::size_t i = 0; i < t.size(); ++i)
        {
            if (i > 0) out += '|';
            out += t[i].get<std::string>();
        }
        return out;
    }
    return "any";
}

Json parseJsonStrict (const std::string& text, const std::string& label)
{
    if (! agent::checkJsonDepth (text, agent::kMaxJsonDepth))
        throw EditError (label + " JSON 嵌套深度超过限制（64）");
    try
    {
        return Json::parse (text);
    }
    catch (const Json::exception& e)
    {
        throw EditError (label + " JSON 解析失败：" + e.what());
    }
}

std::string resolveStringSource (const std::string& key, const std::string& raw, std::istream& in, bool forceFile)
{
    if (raw == "-" && (key == "text" || key == "notes"))
        return readAllStream (in);
    if (raw.size() > 1 && raw[0] == '@')
    {
        const auto path = fromUtf8 (raw.substr (1));
        std::error_code ec;
        if (forceFile || std::filesystem::exists (path, ec))
            return agent::readTextFileUtf8 (path);
    }
    return raw;
}

Json convertScalarOrUnion (const std::string& key, const std::string& raw, const Json& schema, std::istream& in)
{
    const bool allowBool = schemaAllowsType (schema, "boolean");
    const bool allowInt = schemaAllowsType (schema, "integer");
    const bool allowNum = schemaAllowsType (schema, "number");
    const bool allowStr = schemaAllowsType (schema, "string");
    const bool allowObj = schemaAllowsType (schema, "object");
    const bool allowArr = schemaAllowsType (schema, "array");

    if (allowObj && ! allowStr)
    {
        Json v = parseJsonStrict (raw, "参数 " + key);
        if (! v.is_object())
            throw EditError ("参数 --" + key + " 需要 JSON 对象");
        return v;
    }

    if (allowArr && ! allowStr)
    {
        if (! raw.empty() && raw[0] == '[')
        {
            Json v = parseJsonStrict (raw, "参数 " + key);
            if (! v.is_array())
                throw EditError ("参数 --" + key + " 需要 JSON 数组");
            return v;
        }
        Json arr = Json::array();
        if (! raw.empty())
        {
            const Json itemSchema = schema.contains ("items") ? schema["items"] : Json { { "type", "string" } };
            std::size_t pos = 0;
            for (;;)
            {
                const std::size_t comma = raw.find (',', pos);
                const std::string part = comma == std::string::npos ? raw.substr (pos) : raw.substr (pos, comma - pos);
                arr.push_back (convertScalarOrUnion (key, part, itemSchema, in));
                if (comma == std::string::npos)
                    break;
                pos = comma + 1;
            }
        }
        return arr;
    }

    if (allowBool && ! allowStr && ! allowInt && ! allowNum)
    {
        bool b = false;
        if (! parseBoolWord (raw, b))
            throw EditError ("参数 --" + key + " 需要布尔值（true/false），收到：" + raw);
        return b;
    }

    if (allowInt)
    {
        std::int64_t iv = 0;
        if (parseStrictInt64 (raw, iv))
            return iv;
        if (! allowNum && ! allowStr)
            throw EditError ("参数 --" + key + " 需要整数，收到：" + raw);
    }

    if (allowNum)
    {
        double dv = 0.0;
        if (parseStrictDouble (raw, dv))
            return dv;
        if (! allowStr)
            throw EditError ("参数 --" + key + " 需要数字，收到：" + raw);
    }

    if (allowBool)
    {
        bool b = false;
        if (parseBoolWord (raw, b))
            return b;
    }

    if (allowStr)
    {
        const bool forceFile = (key == "text" || key == "notes");
        return resolveStringSource (key, raw, in, forceFile);
    }

    return raw;
}

bool looksLikeNextFlag (const std::string& tok)
{
    if (tok == "-" || tok.empty())
        return false;
    if (tok.rfind ("--", 0) == 0)
        return true;
    return false;
}

std::string flagToKey (const std::string& flag)
{
    std::string key = flag;
    std::replace (key.begin(), key.end(), '-', '_');
    return key;
}

std::string keyToFlag (const std::string& key)
{
    std::string flag = key;
    std::replace (flag.begin(), flag.end(), '_', '-');
    return "--" + flag;
}

std::string listAllowedFlags (const OpSpec& op)
{
    std::string out;
    if (op.schema.contains ("properties") && op.schema["properties"].is_object())
    {
        std::size_t idx = 0;
        for (const auto& [k, v] : op.schema["properties"].items())
        {
            (void) v;
            if (idx++ > 0) out += ", ";
            out += keyToFlag (k);
        }
    }
    return out;
}

int printOps (const std::vector<std::string>& args, std::ostream& out, std::ostream& err)
{
    bool asJson = false;
    bool pretty = false;
    for (std::size_t i = 1; i < args.size(); ++i)
    {
        if (args[i] == "--json") asJson = true;
        else if (args[i] == "--pretty") pretty = true;
        else
        {
            err << "未知选项：" << args[i] << "\n";
            return kExitUsage;
        }
    }

    if (asJson)
    {
        Json list = Json::array();
        for (const auto& op : allOps())
        {
            list.push_back ({
                { "name", op.name },
                { "summary", op.summary },
                { "description", op.description },
                { "readOnly", op.readOnly },
                { "userOnly", op.userOnly },
                { "writesFiles", op.writesFiles },
                { "schema", op.schema }
            });
        }
        out << list.dump (pretty ? 2 : -1, ' ', false, Json::error_handler_t::replace) << '\n';
        return kExitOk;
    }

    for (const auto& op : allOps())
    {
        out << op.name;
        if (op.readOnly) out << " [只读]";
        if (op.userOnly) out << " [仅用户]";
        out << " - " << op.summary << '\n';
    }
    return kExitOk;
}

int printOpHelp (const std::string& opName, std::ostream& out, std::ostream& err)
{
    const OpSpec* op = findOp (opName);
    if (! op)
    {
        err << "未知命令：" << opName << "\n可用 `barline-cli ops` 查看全部命令。\n";
        return kExitUsage;
    }

    out << op->name << " - " << op->summary << '\n';
    if (op->readOnly) out << "属性: 只读\n";
    if (op->userOnly) out << "属性: 仅限用户调用\n";
    if (op->writesFiles) out << "属性: 会写入外部文件\n";
    out << '\n' << op->description << "\n\n参数:\n";

    std::unordered_map<std::string, bool> required;
    if (op->schema.contains ("required") && op->schema["required"].is_array())
        for (const auto& r : op->schema["required"])
            if (r.is_string())
                required[r.get<std::string>()] = true;

    if (! op->schema.contains ("properties") || op->schema["properties"].empty())
    {
        out << "  （无）\n";
    }
    else
    {
        for (const auto& [k, prop] : op->schema["properties"].items())
        {
            out << "  " << keyToFlag (k) << " <" << schemaTypeLabel (prop) << ">";
            if (required[k]) out << " [必填]";
            if (prop.contains ("description") && prop["description"].is_string())
                out << "  " << prop["description"].get<std::string>();
            if (prop.contains ("enum"))
                out << "  可选: " << prop["enum"].dump();
            if (prop.contains ("minimum"))
                out << "  最小: " << prop["minimum"].dump();
            if (prop.contains ("maximum"))
                out << "  最大: " << prop["maximum"].dump();
            out << '\n';
        }
    }
    out << "\nJSON Schema:\n" << op->schema.dump (2, ' ', false, Json::error_handler_t::replace) << '\n';
    return kExitOk;
}

int runStatus (const std::vector<std::string>& args, std::ostream& out, std::ostream& err)
{
    bool pretty = false;
    std::string client = agent::getEnvUtf8 ("BARLINE_CLIENT");
    for (std::size_t i = 1; i < args.size(); ++i)
    {
        if (args[i] == "--pretty") pretty = true;
        else if (args[i] == "--client" && i + 1 < args.size()) client = args[++i];
        else if (args[i].rfind ("--client=", 0) == 0) client = args[i].substr (9);
        else
        {
            err << "未知选项：" << args[i] << "\n";
            return kExitUsage;
        }
    }

    const std::string pipeName = defaultPipeName();
    auto ipc = IpcClient::connect (pipeName);
    if (! ipc)
    {
        const Json res {
            { "ok", false },
            { "running", false },
            { "pipe", pipeName }
        };
        out << res.dump (pretty ? 2 : -1, ' ', false, Json::error_handler_t::replace) << '\n';
        err << "未检测到正在运行的 Barline（管道 " << pipeName << "）。\n";
        return kExitUnreachable;
    }

    try
    {
        const Json ov = ipc->call (client, "get_overview", Json::object());
        if (! ov.value ("ok", false))
        {
            err << ov.value ("error", std::string ("获取状态失败")) << '\n';
            return kExitOpFailed;
        }
        Json res {
            { "ok", true },
            { "running", true },
            { "pipe", pipeName },
            { "title", ov.value ("title", std::string {}) },
            { "revision", ov.value ("revision", std::uint64_t { 0 }) },
            { "bars", ov.value ("bars", 0) },
            { "duration_seconds", ov.value ("duration_seconds", 0.0) },
            { "agent_mode", ov.value ("agent_mode", std::string {}) },
            { "has_draft", ov.value ("has_draft", false) },
            { "tracks", ov.contains ("tracks") && ov["tracks"].is_array() ? ov["tracks"].size() : std::size_t { 0 } }
        };
        for (const char* key : { "file", "path", "current_file" })
        {
            if (ov.contains (key) && ov[key].is_string())
            {
                res["file"] = ov[key];
                break;
            }
        }
        if (ov.contains ("dirty") && ov["dirty"].is_boolean())
            res["dirty"] = ov["dirty"];

        out << res.dump (pretty ? 2 : -1, ' ', false, Json::error_handler_t::replace) << '\n';
        return kExitOk;
    }
    catch (const std::exception& e)
    {
        err << "查询 Barline 状态失败：" << e.what() << '\n';
        return kExitUnreachable;
    }
}

int runMcpCmd (const std::vector<std::string>& args, std::istream& in, std::ostream& out, std::ostream& err,
               OpServices& services, const std::filesystem::path& guide)
{
    std::optional<std::filesystem::path> fileOpt;
    std::string fallbackClient = agent::getEnvUtf8 ("BARLINE_CLIENT");

    for (std::size_t i = 1; i < args.size(); ++i)
    {
        const std::string& tok = args[i];
        if (tok == "--file")
        {
            if (i + 1 >= args.size())
            {
                err << "--file 缺少路径参数\n";
                return kExitUsage;
            }
            fileOpt = fromUtf8 (args[++i]);
        }
        else if (tok.rfind ("--file=", 0) == 0)
        {
            fileOpt = fromUtf8 (tok.substr (7));
        }
        else if (tok == "--client")
        {
            if (i + 1 >= args.size())
            {
                err << "--client 缺少名称参数\n";
                return kExitUsage;
            }
            fallbackClient = args[++i];
        }
        else if (tok.rfind ("--client=", 0) == 0)
        {
            fallbackClient = tok.substr (9);
        }
        else
        {
            err << "未知选项：" << tok << "\n";
            return kExitUsage;
        }
    }

    McpOptions opts;
    opts.guide = guide;
    opts.connect = [&services, fileOpt, fallbackClient] (const std::string& clientName)
    {
        const std::string effective = (clientName.empty() || clientName == "mcp") && ! fallbackClient.empty()
            ? fallbackClient
            : clientName;
        return chooseBackend (effective, fileOpt, services);
    };
    return runMcpServer (in, out, opts);
}

} // namespace

int runCli (const std::vector<std::string>& args, std::istream& in, std::ostream& out, std::ostream& err,
            OpServices& services, const std::filesystem::path& guide)
{
    if (args.empty() || args[0] == "--help" || args[0] == "-h" || (args[0] == "help" && args.size() == 1))
    {
        printShortHelp (out);
        return kExitOk;
    }

    const std::string& cmd = args[0];
    if (cmd == "ops")
        return printOps (args, out, err);
    if (cmd == "help")
    {
        if (args.size() != 2)
        {
            err << "用法：barline-cli help <命令>\n";
            return kExitUsage;
        }
        return printOpHelp (args[1], out, err);
    }
    if (cmd == "status")
        return runStatus (args, out, err);
    if (cmd == "mcp")
        return runMcpCmd (args, in, out, err, services, guide);

    const OpSpec* op = findOp (cmd);
    if (! op)
    {
        err << "未知命令：" << cmd << "\n运行 `barline-cli ops` 查看全部命令。\n";
        return kExitUsage;
    }

    const Json props = op->schema.contains ("properties") && op->schema["properties"].is_object()
        ? op->schema["properties"]
        : Json::object();

    std::optional<std::filesystem::path> fileOpt;
    std::string client = agent::getEnvUtf8 ("BARLINE_CLIENT");
    bool pretty = false;
    bool textMode = false;
    std::optional<std::string> rawArgsOpt;
    std::vector<std::pair<std::string, Json>> flagOverrides;

    try
    {
        for (std::size_t i = 1; i < args.size(); ++i)
        {
            const std::string& tok = args[i];
            if (tok.rfind ("--", 0) != 0 || tok.size() == 2)
                throw EditError ("无法识别的参数：" + tok);

            std::string flagName;
            std::optional<std::string> eqValue;
            const std::size_t eqPos = tok.find ('=', 2);
            if (eqPos != std::string::npos)
            {
                flagName = tok.substr (2, eqPos - 2);
                eqValue = tok.substr (eqPos + 1);
            }
            else
            {
                flagName = tok.substr (2);
            }

            auto needValue = [&] () -> std::string
            {
                if (eqValue.has_value())
                    return *eqValue;
                if (i + 1 >= args.size())
                    throw EditError ("选项 --" + flagName + " 缺少值");
                return args[++i];
            };

            if (flagName == "file")
            {
                fileOpt = fromUtf8 (needValue());
                continue;
            }
            if (flagName == "client")
            {
                client = needValue();
                continue;
            }
            if (flagName == "args")
            {
                rawArgsOpt = needValue();
                continue;
            }
            if (flagName == "pretty")
            {
                if (eqValue.has_value())
                {
                    bool b = false;
                    if (! parseBoolWord (*eqValue, b))
                        throw EditError ("--pretty 需要布尔值");
                    pretty = b;
                }
                else
                {
                    pretty = true;
                }
                continue;
            }
            if (flagName == "text")
            {
                if (props.contains ("text") && (eqValue.has_value() || (i + 1 < args.size() && ! looksLikeNextFlag (args[i + 1]))))
                {
                    // For write_notes, --text carries the NoteText payload; keep output mode flag false.
                }
                else
                {
                    textMode = true;
                    continue;
                }
            }

            const std::string key = flagToKey (flagName);
            if (! props.contains (key))
            {
                // Support --no-<bool-flag> shorthand when <bool-flag> is a boolean property.
                if (flagName.rfind ("no-", 0) == 0 && ! eqValue.has_value())
                {
                    const std::string posKey = flagToKey (flagName.substr (3));
                    if (props.contains (posKey) && schemaAllowsType (props[posKey], "boolean"))
                    {
                        flagOverrides.emplace_back (posKey, false);
                        continue;
                    }
                }
                const std::string allowed = listAllowedFlags (*op);
                throw EditError ("未知选项：--" + flagName
                                 + (allowed.empty() ? "（此命令没有参数）" : ("（可用：" + allowed + "）")));
            }

            const Json& propSchema = props[key];
            if (schemaAllowsType (propSchema, "boolean") && ! schemaAllowsType (propSchema, "string")
                && ! schemaAllowsType (propSchema, "integer") && ! schemaAllowsType (propSchema, "number"))
            {
                if (eqValue.has_value())
                {
                    bool b = false;
                    if (! parseBoolWord (*eqValue, b))
                        throw EditError ("选项 --" + flagName + " 需要布尔值，收到：" + *eqValue);
                    flagOverrides.emplace_back (key, b);
                }
                else if (i + 1 < args.size() && ! looksLikeNextFlag (args[i + 1]))
                {
                    bool b = false;
                    if (! parseBoolWord (args[i + 1], b))
                        throw EditError ("选项 --" + flagName + " 需要布尔值，收到：" + args[i + 1]);
                    ++i;
                    flagOverrides.emplace_back (key, b);
                }
                else
                {
                    flagOverrides.emplace_back (key, true);
                }
                continue;
            }

            const std::string valStr = needValue();
            flagOverrides.emplace_back (key, convertScalarOrUnion (key, valStr, propSchema, in));
        }

        Json opArgs = Json::object();
        if (rawArgsOpt.has_value())
        {
            const std::string& spec = *rawArgsOpt;
            std::string jsonText;
            if (spec == "-")
                jsonText = readAllStream (in);
            else if (spec.size() > 1 && spec[0] == '@')
                jsonText = agent::readTextFileUtf8 (fromUtf8 (spec.substr (1)));
            else
                jsonText = spec;

            opArgs = parseJsonStrict (jsonText, "--args");
            if (! opArgs.is_object())
                throw EditError ("--args 必须是 JSON 对象");
        }

        for (auto& [k, v] : flagOverrides)
            opArgs[k] = std::move (v);

        auto backend = chooseBackend (client, fileOpt, services);
        const Json res = backend->call (cmd, opArgs);
        if (! res.value ("ok", false))
        {
            err << res.value ("error", std::string ("命令执行失败")) << '\n';
            return res.value ("code", "") == "unreachable" ? kExitUnreachable : kExitOpFailed;
        }

        if (textMode && cmd == "get_notes")
        {
            const std::string notes = res.value ("text", std::string {});
            out << notes;
            if (! notes.empty() && notes.back() != '\n')
                out << '\n';
            return kExitOk;
        }

        out << res.dump (pretty ? 2 : -1, ' ', false, Json::error_handler_t::replace) << '\n';
        return kExitOk;
    }
    catch (const EditError& e)
    {
        err << e.what() << '\n';
        return kExitUsage;
    }
}

} // namespace bl
