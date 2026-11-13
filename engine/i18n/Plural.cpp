#include "i18n/Plural.h"
#include "i18n/I18n.h"

#include <cstdio>
#include <cstring>

namespace i18n {

const char* pluralCategoryName(PluralCategory c) {
    return c == PluralCategory::One ? "one" : "other";
}

PluralCategory pluralCategory(long long n, const char* langCode) {
    if (langCode == nullptr) return PluralCategory::Other;
    // 语言族判别只看主标签（zh-CN / en-US 都取前缀）。
    const bool isEn = std::strncmp(langCode, "en", 2) == 0;
    // zh（及全部变体）：CLDR 规则 = 恒 other（中文无复数形态）。
    if (!isEn) return PluralCategory::Other;
    // en（及全部变体）：整数 n==1 → one；其余（0、2、负数、小数）→ other。
    // ⚠ CLDR 里 0 是 other（"0 items"），不是 many —— 这是最常被写错
    //   的一条；自检钉死它。
    return n == 1 ? PluralCategory::One : PluralCategory::Other;
}

const char* trPlural(const char* englishOne, const char* englishOther,
                     long long n) {
    // 中文恒 other：两种词形在 zh 里语义相同（CLDR 官方结论）。
    // 英文按 n 判 one/other。
    const PluralCategory c =
        pluralCategory(n, languageCode(language()));
    return c == PluralCategory::One ? englishOne : englishOther;
}

int formatNumber(long long n, char* out, int outCap) {
    if (outCap < 2) return 0;
    // 逐位收集（从个位），每 3 位插一个 ','。
    char digits[32];
    int nd = 0;
    unsigned long long v =
        n < 0 ? static_cast<unsigned long long>(-(n + 1)) + 1ull
              : static_cast<unsigned long long>(n);
    if (v == 0) digits[nd++] = '0';
    while (v > 0) {
        digits[nd++] = static_cast<char>('0' + (v % 10));
        v /= 10;
    }
    // 产出长度：符号 + 数字 + 逗号数
    const int commas = (nd - 1) / 3;
    const int len = (n < 0 ? 1 : 0) + nd + commas + 1;
    if (len > outCap) return 0;   // 容量不够 → 调用方给大缓冲（可判定失败）
    int w = 0;
    if (n < 0) out[w++] = '-';
    for (int i = nd - 1; i >= 0; --i) {
        out[w++] = digits[i];
        // i 是「从个位数起的剩余位数」：i>0 且 i%3==0 → 该插逗号
        if (i > 0 && i % 3 == 0) out[w++] = ',';
    }
    out[w] = '\0';
    return w + 1;
}

// ------------------------------------------------------------ 自检

namespace {

int g_pass = 0, g_fail = 0;

void check(const char* name, bool ok, const char* detail = "") {
    ++(ok ? g_pass : g_fail);
    std::printf("PLURAL-TEST %s result=%s %s\n", name,
                ok ? "ok" : "fail", detail);
}

void expectFmt(const char* name, long long n, const char* want) {
    char buf[40];
    const int r = formatNumber(n, buf, sizeof buf);
    char detail[80];
    std::snprintf(detail, sizeof detail, "got=%s want=%s", buf, want);
    check(name, r > 0 && std::strcmp(buf, want) == 0, detail);
}

} // namespace

int runPluralSelfTest() {
    g_pass = g_fail = 0;

    // ① en 复数规则：1 → one；0/2/-1 → other（0 是 other 是 CLDR 最易错点）
    check("en_one", pluralCategory(1, "en") == PluralCategory::One);
    check("en_zero_is_other", pluralCategory(0, "en") == PluralCategory::Other);
    check("en_two_other", pluralCategory(2, "en") == PluralCategory::Other);
    check("en_negative_other",
          pluralCategory(-1, "en") == PluralCategory::Other);
    check("en_variant_us", pluralCategory(1, "en-US") == PluralCategory::One);

    // ② zh 恒 other（含 1 —— 中文没有单复数形态）
    check("zh_one_is_other", pluralCategory(1, "zh") == PluralCategory::Other);
    check("zh_variant_cn", pluralCategory(1, "zh-CN") == PluralCategory::Other);
    check("unknown_lang_other",
          pluralCategory(1, "xx") == PluralCategory::Other);

    // ③ trPlural 按当前语言选词形：切换语言（末尾恢复，不留副作用）
    {
        const int saved = language();
        setLanguage(0);   // English
        const char* e1 = trPlural("%d item", "%d items", 1);
        const char* e2 = trPlural("%d item", "%d items", 5);
        check("trplural_en", std::strcmp(e1, "%d item") == 0 &&
                              std::strcmp(e2, "%d items") == 0);
        setLanguage(1);   // 中文 → 恒 other（词形不区分）
        const char* z1 = trPlural("%d item", "%d items", 1);
        check("trplural_zh_always_other",
              std::strcmp(z1, "%d items") == 0);
        setLanguage(saved);
    }

    // ④ 数字格式化
    expectFmt("fmt_zero", 0, "0");
    expectFmt("fmt_simple", 42, "42");
    expectFmt("fmt_thousand", 1234, "1,234");
    expectFmt("fmt_million", 1234567, "1,234,567");
    expectFmt("fmt_negative", -9876, "-9,876");
    expectFmt("fmt_exact_k", 1000, "1,000");
    expectFmt("fmt_big", 999999999ll, "999,999,999");

    // ⑤ 容量不足 → 返回 0（不写半截）
    {
        char small[4];
        const int r = formatNumber(123456, small, sizeof small);
        check("fmt_insufficient_cap", r == 0);
    }

    std::printf("PLURAL-TOTAL pass=%d fail=%d\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}

} // namespace i18n
