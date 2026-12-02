// sigcheck — 离线特征码校验器（R3nzSkin 国服适配配套工具）
//
// 目的：上游 Memory::Search() 的 find_signature() 只返回"第一处命中"，
//       于是"第一个命中恰好是目标函数"就变成了运气问题。本工具补上验证这一步：
//       打印全部命中，并按 read / relative / call 三种语义解引用，
//       让你判断"所有命中是否指向同一个目标"。
//
// 用法：
//   sigcheck.exe --dump <file> --sig "<pattern>" [--read|--relative|--call]
//                [--data-only] [--max <n>] [--image-size <hex>]
//   sigcheck.exe --selftest                       # 内置用例，验证工具本身
//
// pattern 语法与 R3nzSkin 完全一致：十六进制字节 + '?' 或 '??' 通配，空格分隔。
// 例："48 8B 0D ? ? ? ? 48 8B DA 48 8B 52 30"
//
// 编译（x64 Native Tools 命令行）：
//   cl /std:c++17 /O2 /EHsc /Fe:sigcheck.exe sigcheck.cpp
//
// 说明：--dump 接受"任意二进制文件"（运行时抓取的模块镜像、或磁盘 PE 均可）。
//       --data-only 时，若文件是合法 PE，则只扫第一个节区（等价上游行为，即 .text）；
//       默认扫描整个文件，用于在镜像 dump 上定位"漏扫"情况。
//       --image-size 用于把"命中偏移"换算成 RVA 后做范围判定（镜像大小，十六进制）。

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <string>
#include <vector>
#include <cctype>

namespace {

struct PatternByte {
    std::int32_t value; // -1 = 通配
};

// 与 memory.cpp 的 pattern_to_byte 保持一致的解析逻辑。
// 上游用 strtoul(current, &current, 16) 推进指针，遇到 '?' 时跳过 1~2 个字符。
// 这里做等价实现，但对畸形输入给出明确报错，而不是静默截断。
bool parsePattern(const char* text, std::vector<PatternByte>& out, std::string& err)
{
    out.clear();
    const char* p{ text };
    while (*p) {
        if (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') { ++p; continue; }

        if (*p == '?') {
            ++p;
            if (*p == '?') ++p;
            out.push_back({ -1 });
            continue;
        }

        if (!std::isxdigit(static_cast<unsigned char>(*p))) {
            err = std::string("非法字符 '") + *p + "' 位于偏移 " + std::to_string(p - text);
            return false;
        }

        char* end{ nullptr };
        const unsigned long v = std::strtoul(p, &end, 16);
        if (end == p || v > 0xFF) {
            err = std::string("无法解析十六进制字节，位于偏移 ") + std::to_string(p - text);
            return false;
        }
        out.push_back({ static_cast<std::int32_t>(v) });
        p = end;
    }

    if (out.empty()) { err = "空特征码"; return false; }
    return true;
}

// 对应上游 memory.cpp 的
//   address = *reinterpret_cast<std::uint8_t**>(address + (pattern.find_first_of('?') / 3));
// 即"把命中处当作一条 RIP 相对寻址指令，取 32 位位移并按第一个通配符的位置定位操作数"。
// 这里直接采用上游同一算法，保证输出与运行时行为一致。
std::size_t firstWildcardByteIndex(const std::vector<PatternByte>& pat)
{
    for (std::size_t i = 0; i < pat.size(); ++i)
        if (pat[i].value == -1)
            return i; // 已折算为"字节序号"，与 find_first_of('?')/3 等价
    return 0;
}

struct Hit {
    std::size_t offset{ 0 };     // 在文件中的偏移
    std::uint64_t target{ 0 };   // 按语义解引用后的目标（0 表示未解析）
    bool targetValid{ false };   // 目标是否落在镜像范围内（若给了 image-size）
    std::string note;
};

void printUsage()
{
    std::puts(
        "sigcheck — offline signature verifier for R3nzSkin\n"
        "\n"
        "  sigcheck.exe --dump <file> --sig \"<pattern>\" [options]\n"
        "  sigcheck.exe --selftest\n"
        "\n"
        "options:\n"
        "  --read        解引用语义：把命中处当作立即数指针槽（对应 offset_signature.read）\n"
        "  --relative    RIP 相对语义：target = hit + *(int32*)(hit+3) + 7（对应 .relative）\n"
        "  --call        调用语义：若 hit[0]==0xE8，target = hit + *(int32*)(hit+1) + 5\n"
        "  --data-only   若输入是合法 PE，只扫描第一个节区（等价上游 .text 行为）\n"
        "  --image-size  镜像大小（十六进制，如 0x2A00000），用于目标范围判定\n"
        "  --max <n>     最多输出 n 条命中（默认 64）\n"
        "  --ctx <n>     每条命中打印 n 字节上下文（默认 16）\n");
}

bool readFile(const char* path, std::vector<std::uint8_t>& buf, std::string& err)
{
    std::FILE* f{ nullptr };
#ifdef _MSC_VER
    if (::fopen_s(&f, path, "rb") != 0 || !f) { err = "无法打开文件"; return false; }
#else
    f = std::fopen(path, "rb");
    if (!f) { err = "无法打开文件"; return false; }
#endif
    std::fseek(f, 0, SEEK_END);
    const long long size = std::ftell(f);
    if (size <= 0) { std::fclose(f); err = "文件为空或无法定位大小"; return false; }
    std::fseek(f, 0, SEEK_SET);
    buf.resize(static_cast<std::size_t>(size));
    const std::size_t got = std::fread(buf.data(), 1, buf.size(), f);
    std::fclose(f);
    if (got != buf.size()) { err = "读取长度不符"; return false; }
    return true;
}

struct PeScanRange {
    std::size_t begin{ 0 };
    std::size_t length{ 0 };
    bool valid{ false };
};

// 尽量与 memory.cpp 的取段方式对齐：IMAGE_FIRST_SECTION(ntHeaders) -> SizeOfRawData。
// 但注意：运行期 scanBytes 用的是 VirtualAddress 作基址、SizeOfRawData 作长度，
// 这在镜像内存中可能与磁盘布局不一致。工具里对"文件内的节"用 PointerToRawData，
// 因为 --dump 传入的是文件字节。
PeScanRange firstSectionRange(const std::vector<std::uint8_t>& buf)
{
    PeScanRange r{};
    if (buf.size() < 0x40) return r;
    if (buf[0] != 'M' || buf[1] != 'Z') return r;

    const auto e_lfanew = *reinterpret_cast<const std::uint32_t*>(buf.data() + 0x3C);
    if (e_lfanew == 0 || e_lfanew + 0x18 >= buf.size()) return r;
    if (std::memcmp(buf.data() + e_lfanew, "PE\0\0", 4) != 0) return r;

    const std::size_t fileHdr = e_lfanew + 4;
    const std::uint16_t numSections = *reinterpret_cast<const std::uint16_t*>(buf.data() + fileHdr + 2);
    const std::uint16_t optHdrSize = *reinterpret_cast<const std::uint16_t*>(buf.data() + fileHdr + 16);

    std::size_t sec = fileHdr + 20 + optHdrSize;
    for (std::uint16_t i = 0; i < numSections; ++i, sec += 40) {
        if (sec + 40 > buf.size()) break;
        const std::uint32_t sizeRaw = *reinterpret_cast<const std::uint32_t*>(buf.data() + sec + 16);
        const std::uint32_t ptrRaw = *reinterpret_cast<const std::uint32_t*>(buf.data() + sec + 20);
        if (sizeRaw == 0 || ptrRaw == 0) continue;
        if (static_cast<std::size_t>(ptrRaw) + sizeRaw > buf.size()) continue;
        r.begin = ptrRaw;
        r.length = sizeRaw;
        r.valid = true;
        break;
    }
    return r;
}

std::string hexBytes(const std::uint8_t* p, std::size_t n)
{
    std::string s;
    char tmp[4];
    for (std::size_t i = 0; i < n; ++i) {
        std::snprintf(tmp, sizeof(tmp), "%02X ", p[i]);
        s += tmp;
    }
    if (!s.empty()) s.pop_back();
    return s;
}

int runSelftest()
{
    // 用例：特征码本身含通配，验证解析 + 匹配 + 唯一性判定。
    struct Case {
        const char* name;
        std::vector<std::uint8_t> data;
        const char* pattern;
        std::size_t expectHits;
    };

    // 构造一段假代码：两个函数各自以 E8 <rel32> 开头，rel32 指向不同目标
    std::vector<std::uint8_t> code(64, 0x90);
    code[0] = 0xE8; // call +0x10  -> target = 0 + 0x10 + 5 = 0x15
    const std::int32_t rel1 = 0x10;
    std::memcpy(&code[1], &rel1, 4);
    code[8] = 0xE8; // call +0x20
    const std::int32_t rel2 = 0x20;
    std::memcpy(&code[9], &rel2, 4);

    const Case cases[] = {
        { "通配匹配（应命中 2 处）", code, "E8 ? ? ? ? 90 90 90", 2 },
        { "精确匹配（应命中 1 处）", code, "E8 10 00 00 00 90 90 90", 1 },
        { "不存在（应命中 0 处）", code, "41 42 43 44", 0 },
    };

    int failed = 0;
    for (const auto& c : cases) {
        std::vector<PatternByte> pat;
        std::string err;
        if (!parsePattern(c.pattern, pat, err)) {
            std::printf("[FAIL] %s: 解析失败 %s\n", c.name, err.c_str());
            ++failed;
            continue;
        }
        std::size_t hits = 0;
        for (std::size_t i = 0; i + pat.size() <= c.data.size(); ++i) {
            bool ok = true;
            for (std::size_t j = 0; j < pat.size(); ++j) {
                if (pat[j].value != -1 && c.data[i + j] != pat[j].value) { ok = false; break; }
            }
            if (ok) ++hits;
        }
        if (hits == c.expectHits) {
            std::printf("[ OK ] %s -> hits=%zu\n", c.name, hits);
        } else {
            std::printf("[FAIL] %s -> 期望 %zu 实际 %zu\n", c.name, c.expectHits, hits);
            ++failed;
        }
    }

    // call 语义验证
    {
        const std::size_t hit = 0;
        std::int32_t rel = 0;
        std::memcpy(&rel, &code[1], 4);
        const std::uint64_t target = hit + static_cast<std::uint64_t>(rel) + 5;
        if (target == 0x15) std::printf("[ OK ] call 语义 -> target=0x15\n");
        else { std::printf("[FAIL] call 语义 -> target=0x%llX（期望 0x15）\n", (unsigned long long)target); ++failed; }
    }

    // ---- 唯一性判定用例（与 Python 版对齐）----

    // 多命中但都指向同一目标：应判为可用
    {
        std::vector<std::uint8_t> c2(128, 0x90);
        for (const std::size_t pos : { static_cast<std::size_t>(0), static_cast<std::size_t>(64) }) {
            c2[pos] = 0xE8;
            const std::int32_t r = static_cast<std::int32_t>(0x100 - pos - 5);
            std::memcpy(&c2[pos + 1], &r, 4);
        }
        std::vector<PatternByte> pat;
        std::string err;
        parsePattern("E8 ? ? ? ?", pat, err);
        std::vector<std::uint64_t> targets;
        for (std::size_t i = 0; i + pat.size() <= c2.size(); ++i) {
            bool ok = true;
            for (std::size_t j = 0; j < pat.size(); ++j)
                if (pat[j].value != -1 && c2[i + j] != pat[j].value) { ok = false; break; }
            if (!ok) continue;
            std::int32_t r = 0;
            std::memcpy(&r, &c2[i + 1], 4);
            targets.push_back(i + static_cast<std::uint64_t>(r) + 5);
        }
        const bool same = targets.size() == 2 && targets[0] == 0x100 && targets[1] == 0x100;
        if (same) std::printf("[ OK ] 多命中同目标 -> 判定为可用（hits=2, target=0x100）\n");
        else { std::printf("[FAIL] 多命中同目标 -> hits=%zu\n", targets.size()); ++failed; }
    }

    // 多命中不同目标：应判为不可用
    {
        std::vector<std::uint8_t> c3(128, 0x90);
        c3[0] = 0xE8;  { std::int32_t r = 0x10; std::memcpy(&c3[1], &r, 4); }
        c3[64] = 0xE8; { std::int32_t r = 0x40; std::memcpy(&c3[65], &r, 4); }
        std::vector<PatternByte> pat;
        std::string err;
        parsePattern("E8 ? ? ? ?", pat, err);
        std::vector<std::uint64_t> targets;
        for (std::size_t i = 0; i + pat.size() <= c3.size(); ++i) {
            bool ok = true;
            for (std::size_t j = 0; j < pat.size(); ++j)
                if (pat[j].value != -1 && c3[i + j] != pat[j].value) { ok = false; break; }
            if (!ok) continue;
            std::int32_t r = 0;
            std::memcpy(&r, &c3[i + 1], 4);
            targets.push_back(i + static_cast<std::uint64_t>(r) + 5);
        }
        std::uint64_t a = targets.empty() ? 0 : targets[0];
        std::uint64_t b = targets.size() < 2 ? a : targets[1];
        if (targets.size() == 2 && a != b) std::printf("[ OK ] 多命中多目标 -> 判定为不可用（需加长码）\n");
        else { std::printf("[FAIL] 多命中多目标 -> hits=%zu\n", targets.size()); ++failed; }
    }

    // 命中但解不出（首字节非 E8 + call 语义）：不得判为可用
    {
        std::vector<std::uint8_t> c4(41, 0x90);
        const std::uint8_t head[5] = { 0x48, 0x83, 0xEC, 0x28, 0xE8 };
        std::memcpy(c4.data(), head, 5);
        std::vector<PatternByte> pat;
        std::string err;
        parsePattern("48 83 EC 28 E8", pat, err);
        std::size_t resolved = 0;
        for (std::size_t i = 0; i + pat.size() <= c4.size(); ++i) {
            bool ok = true;
            for (std::size_t j = 0; j < pat.size(); ++j)
                if (pat[j].value != -1 && c4[i + j] != pat[j].value) { ok = false; break; }
            if (!ok) continue;
            if (c4[i] == 0xE8) ++resolved;  // call 语义只在首字节为 E8 时成立
        }
        if (resolved == 0) std::printf("[ OK ] 命中但解不出 -> 不会误判为可用\n");
        else { std::printf("[FAIL] 命中但解不出 -> resolved=%zu\n", resolved); ++failed; }
    }

    std::printf("\nselftest: %s\n", failed == 0 ? "PASS" : "FAIL");
    return failed == 0 ? 0 : 1;
}

} // namespace

int main(int argc, char** argv)
{
    if (argc < 2) { printUsage(); return 2; }

    std::string dumpPath;
    std::string sigText;
    bool useRead = false, useRelative = false, useCall = false;
    bool dataOnly = false;
    std::uint64_t imageSize = 0;
    std::size_t maxHits = 64;
    std::size_t ctxBytes = 16;

    for (int i = 1; i < argc; ++i) {
        const std::string a{ argv[i] };
        auto need = [&](const char* what) -> const char* {
            if (i + 1 >= argc) { std::printf("缺少 %s 的参数\n", what); std::exit(2); }
            return argv[++i];
        };
        if (a == "--selftest")      return runSelftest();
        else if (a == "--dump")     dumpPath = need("--dump");
        else if (a == "--sig")      sigText = need("--sig");
        else if (a == "--read")     useRead = true;
        else if (a == "--relative") useRelative = true;
        else if (a == "--call")     useCall = true;
        else if (a == "--data-only") dataOnly = true;
        else if (a == "--image-size") imageSize = std::strtoull(need("--image-size"), nullptr, 16);
        else if (a == "--max")      maxHits = std::strtoull(need("--max"), nullptr, 10);
        else if (a == "--ctx")      ctxBytes = std::strtoull(need("--ctx"), nullptr, 10);
        else if (a == "-h" || a == "--help") { printUsage(); return 0; }
        else { std::printf("未知参数：%s\n", a.c_str()); printUsage(); return 2; }
    }

    if (dumpPath.empty() || sigText.empty()) { printUsage(); return 2; }

    std::vector<PatternByte> pat;
    std::string err;
    if (!parsePattern(sigText.c_str(), pat, err)) {
        std::printf("特征码解析失败：%s\n", err.c_str());
        return 2;
    }

    std::vector<std::uint8_t> buf;
    if (!readFile(dumpPath.c_str(), buf, err)) {
        std::printf("读取 %s 失败：%s\n", dumpPath.c_str(), err.c_str());
        return 2;
    }

    std::size_t begin = 0, length = buf.size();
    if (dataOnly) {
        const auto r = firstSectionRange(buf);
        if (r.valid) { begin = r.begin; length = r.length; std::printf("扫描范围：第一个节区 file+0x%zX 长度 0x%zX\n", begin, length); }
        else std::printf("扫描范围：输入非合法 PE，退回全文件扫描\n");
    } else {
        std::printf("扫描范围：全文件，长度 0x%zX\n", length);
    }

    if (length < pat.size()) { std::printf("文件小于特征码长度，无命中\n"); return 1; }

    std::vector<Hit> hits;
    const std::size_t wildcardIdx = firstWildcardByteIndex(pat);

    for (std::size_t i = begin; i + pat.size() <= begin + length; ++i) {
        bool ok = true;
        for (std::size_t j = 0; j < pat.size(); ++j) {
            if (pat[j].value != -1 && buf[i + j] != static_cast<std::uint8_t>(pat[j].value)) { ok = false; break; }
        }
        if (!ok) continue;

        Hit h{};
        h.offset = i;

        const std::uint8_t* p = buf.data() + i;
        if (useRead) {
            // 上游：*reinterpret_cast<std::uint8_t**>(address + firstWildcardByteIdx)
            const std::size_t at = i + wildcardIdx;
            if (at + 8 <= buf.size()) {
                std::uint64_t v = 0;
                std::memcpy(&v, buf.data() + at, 8);
                h.target = v; h.targetValid = true;
                h.note = "read";
            }
        } else if (useRelative) {
            if (i + 7 <= buf.size()) {
                std::int32_t rel = 0;
                std::memcpy(&rel, p + 3, 4);
                // 必须用带符号运算：相对位移为负时，先转 uint64 会得到巨大正数
                const std::int64_t t = static_cast<std::int64_t>(i) + rel + 7;
                if (t >= 0) {
                    h.target = static_cast<std::uint64_t>(t);
                    h.targetValid = true;
                    h.note = "relative";
                } else {
                    h.note = "relative(负偏移，落到文件起点之前)";
                }
            }
        } else if (useCall) {
            if (p[0] == 0xE8 && i + 5 <= buf.size()) {
                std::int32_t rel = 0;
                std::memcpy(&rel, p + 1, 4);
                const std::int64_t t = static_cast<std::int64_t>(i) + rel + 5;
                if (t >= 0) {
                    h.target = static_cast<std::uint64_t>(t);
                    h.targetValid = true;
                    h.note = "call";
                } else {
                    h.note = "call(负偏移)";
                }
            } else {
                h.note = "非 E8，未解引用";
            }
        }

        hits.push_back(h);
        if (hits.size() >= maxHits) {
            std::printf("命中数达到 --max=%zu，停止扫描\n", maxHits);
            break;
        }
    }

    std::printf("\n特征码：%s\n通配符首位置（字节序号）：%zu\n命中数：%zu\n\n",
                sigText.c_str(), wildcardIdx, hits.size());

    if (hits.empty()) {
        std::printf("判定：hits=0 —— 该码在本 dump 中不存在。国服/外服 build 不同时这是最常见结果，\n"
                    "      需要从本 dump 重新提取，不要沿用另一侧的码。\n");
        return 1;
    }

    // 目标聚合：用于回答"所有命中是否指向同一函数"
    std::vector<std::uint64_t> targets;
    for (const auto& h : hits) {
        const std::size_t ctx = (h.offset + ctxBytes <= buf.size()) ? ctxBytes : (buf.size() - h.offset);
        std::printf("[%3zu] file+0x%08zX  %s\n", &h - hits.data(), h.offset, hexBytes(buf.data() + h.offset, ctx).c_str());
        if (h.targetValid) {
            std::printf("      -> target=0x%llX (%s)", (unsigned long long)h.target, h.note.c_str());
            if (imageSize && h.target >= imageSize)
                std::printf("  [超出 image-size 0x%llX，可疑]", (unsigned long long)imageSize);
            std::printf("\n");
            if (h.target) targets.push_back(h.target);
        } else if (!h.note.empty()) {
            std::printf("      -> %s\n", h.note.c_str());
        }
    }

    // 判定必须以"解引用是否成功"为前提。命中数 != 可用性。
    // 与 Python 版保持一致，否则两实现会给出相反的退出码（差分测试会抓到）。
    const bool anySemantics = useRead || useRelative || useCall;

    if (targets.empty()) {
        if (!anySemantics) {
            std::printf("\n判定：%zu 处命中，但未指定语义，无法确认目标。\n", hits.size());
            std::printf("      请补 --read / --relative / --call 之一后再判定是否可用。\n");
        } else {
            std::printf("\n判定：%zu 处命中，但按所选语义解引用失败 —— 不可用。\n", hits.size());
            std::printf("      码匹配到了，却解不出落在镜像内的目标，说明语义选错或码不完整。\n");
        }
        return 1;
    }

    bool allSame = true;
    for (std::size_t i = 1; i < targets.size(); ++i)
        if (targets[i] != targets[0]) { allSame = false; break; }

    const bool allResolved = (targets.size() == hits.size());

    if (allSame && allResolved) {
        std::printf("\n判定：全部命中解引用到同一目标 0x%llX —— 码足够唯一，可用。\n",
                    (unsigned long long)targets[0]);
        return 0;
    }

    if (allSame) {
        std::printf("\n判定：%zu/%zu 处命中解引用到同一目标 0x%llX。\n",
                    targets.size(), hits.size(), (unsigned long long)targets[0]);
        std::printf("      其余命中未解出，需逐一确认它们是不是同一函数的另一段。\n");
        return 0;
    }

    std::printf("\n判定：命中指向 %zu 个不同目标 —— 码不够唯一，需加长尾部字节后重测。\n",
                targets.size());
    return 1;
}
