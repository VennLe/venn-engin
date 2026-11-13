#pragma once
// ============================================================
// i18n/Plural —— 复数规则与数字格式化（成熟度审视 P2 · 2026-11-12）
//
// ------------------------------------------------------------
// 它补的是什么洞
// ------------------------------------------------------------
// P2 审计：i18n「仅 English / Chinese 两值，无复数 / RTL / 数字日期
// 格式化 / 第三语言」。其中**复数**是游戏 UI 的硬需求（"1 item" vs
// "2 items"、背包数量、倒计时秒数），而中文恰好是「无复数」语言 ——
// 这最容易让人得出「不需要复数系统」的错误结论，直到界面要出英文版。
//
// 本模块交付 CLDR 复数规则的**最小正确实现**：
//   · pluralCategory(n, lang) → one / other（zh 恒 other；en 按
//     n==1 判 one）。zero/few/many 的 CLDR 类别只在引入需要它的
//     第三语言时再加 —— 规则表是数据，加语言不改调用方。
//   · trPlural(one, other, n) → 按当前语言与 n 选词形。中文模式
//     直接给 other（zh 语义上两种词形相同，这是 CLDR 的官方结论，
//     不是偷懒）。
//   · formatNumber(n, lang) → 千位分隔（en/zh 同为 ","）。CJK 大数
//     单位（万 / 亿）是显示层的选配，不属于引擎 i18n 的最小闭环。
//
// 纪律（与 I18n.h 三条纪律同源）
// ------------------------------------------------------------
// · 词条入参必须是**字符串字面量**（可 grep、可校验）。
// · 未来的 verify 判据可以静态扫 `trPlural(` 的两个词形是否都存在
//   词典表里 —— 那是 verify 脚本的事，本模块只保证语义正确。
// ============================================================

#include <cstdint>

namespace i18n {

// CLDR 复数类别（子集）。zh 只用 other；en 用 one/other。
// zero/few/many：引入需要它们的语言（俄 / 阿 / 波）时再加规则。
enum class PluralCategory : int {
    One = 0,
    Other = 1,
    Count
};

const char* pluralCategoryName(PluralCategory c);

// 按语言码（"en" / "zh"）判类别。认不出的语言 → Other
// （保守：错分 other 只是措辞不完美，错分 one 是显示 bug）。
PluralCategory pluralCategory(long long n, const char* langCode);

// 按当前语言选词形（I18n 的 language()）。中文恒 other。
const char* trPlural(const char* englishOne, const char* englishOther,
                     long long n);

// 千位分隔的数字格式化（en/zh 都是 3 位一逗）。负数带前导 '-'。
// 缓冲区由调用方给（不分配 —— 引擎红线：UI 文本路径零堆分配）。
// 返回写入的字符数（含 '\0'）。
int formatNumber(long long n, char* out, int outCap);

// 纯 CPU 自检。锚点 PLURAL-TEST <name> result=ok/fail，
// 结尾 PLURAL-TOTAL pass=%d fail=%d。
int runPluralSelfTest();

} // namespace i18n
