#include "render/SkinningLod.h"

#include <cstdio>

namespace render {
namespace {

int g_pass = 0;

int check(bool ok, const char* name, int& failures) {
    if (ok) {
        ++g_pass;
    } else {
        ++failures;
        std::printf("  [FAIL] %s\n", name);
    }
    return ok ? 0 : 1;
}

}  // namespace

void activeJointRange(int jointCount, int coarseBoneCap,
                      int& first, int& last) {
    first = 0;
    if (jointCount <= 0) {
        last = 0;
        return;
    }
    if (coarseBoneCap <= 0 || coarseBoneCap >= jointCount) {
        last = jointCount;   // 老路径：全量
        return;
    }
    last = coarseBoneCap;    // 前缀保留，保证单次连续 memcpy
}

int activeJointCount(int jointCount, int coarseBoneCap) {
    int first = 0, last = 0;
    activeJointRange(jointCount, coarseBoneCap, first, last);
    return last - first;
}

int ancestorClosedMask(int jointCount, int coarseBoneCap,
                       const int* parents, uint8_t* maskOut) {
    if (jointCount <= 0 || maskOut == nullptr) return 0;
    for (int i = 0; i < jointCount; ++i) maskOut[i] = 0;
    int cap = coarseBoneCap;
    if (cap <= 0 || cap > jointCount) cap = jointCount;
    for (int i = 0; i < cap; ++i) maskOut[i] = 1;

    int opened = 0;
    // 反复向上补祖先，直到一轮没有任何新增（父索引可能有乱序）。
    bool changed = true;
    while (changed) {
        changed = false;
        for (int i = 0; i < jointCount; ++i) {
            if (!maskOut[i]) continue;
            const int p = parents ? parents[i] : -1;
            if (p >= 0 && p < jointCount && !maskOut[p]) {
                maskOut[p] = 1;
                ++opened;
                changed = true;
            }
        }
    }
    return opened;
}

void resetSkinningLodStats(SkinningLodStats& s) {
    s = SkinningLodStats{};
}

void noteSkinningUpload(SkinningLodStats& s, int jointCount,
                        int first, int last) {
    const int n = jointCount > 0 ? jointCount : 0;
    const int lo = (first > 0 && first < n) ? first : 0;
    int hi = (last > lo && last <= n) ? last : n;
    if (hi < lo) hi = lo;
    const int written = hi - lo;
    const int skipped = n - written;
    ++s.uploads;
    if (skipped > 0) ++s.clippedMeshes;
    s.jointsWritten += static_cast<uint64_t>(written);
    s.jointsSkipped += static_cast<uint64_t>(skipped);
    s.bytesSaved += static_cast<uint64_t>(skipped) * kJointMatrixBytes;
}

int runSkinningLodSelfTest() {
    int failures = 0;
    g_pass = 0;
    std::printf("SKINNING-LOD selftest\n");

    int first = -1, last = -1;

    // ① cap=0 是逐位兼容的开关：区间恰好 [0, n)。
    activeJointRange(35, 0, first, last);
    check(first == 0 && last == 35 && activeJointCount(35, 0) == 35,
          "cap=0 keeps the full-range legacy path", failures);
    activeJointRange(35, -7, first, last);
    check(first == 0 && last == 35,
          "negative cap treated as disabled", failures);

    // ② cap >= n 也不裁剪（不能把 36 根骨裁成 35 根还说是"没开"）。
    activeJointRange(35, 35, first, last);
    check(first == 0 && last == 35, "cap==n is unclipped", failures);
    activeJointRange(35, 999, first, last);
    check(first == 0 && last == 35, "cap>n is unclipped", failures);

    // ③ 真正裁剪：连续前缀，单次 memcpy 可用。
    activeJointRange(35, 12, first, last);
    check(first == 0 && last == 12 && activeJointCount(35, 12) == 12,
          "cap<n yields contiguous [0, cap)", failures);
    activeJointRange(1, 1, first, last);
    check(first == 0 && last == 1, "single-joint skeleton", failures);

    // ④ 非法骨骼数不会算出负区间。
    activeJointRange(0, 12, first, last);
    check(first == 0 && last == 0, "zero joints -> empty range", failures);
    activeJointRange(-3, 12, first, last);
    check(first == 0 && last == 0, "negative joints -> empty range", failures);

    // ⑤ 祖先闭合：乱序父索引也必须把整条链打开。
    //    parents: 0=root, 1<-0, 2<-1, 3<-9, 4<-0, 9<-0
    //    cap=4 打开 {0,1,2,3}，3 的祖先 9 与 9 的祖先 0 都得补上。
    const int parents[10] = {-1, 0, 1, 9, 0, 0, 0, 0, 0, 0};
    uint8_t mask[10] = {0};
    const int opened = ancestorClosedMask(10, 4, parents, mask);
    check(opened == 1 && mask[0] && mask[1] && mask[2] && mask[3] &&
              mask[9] && !mask[4],
          "ancestor closure opens missing ancestors only", failures);
    uint8_t full[10] = {0};
    check(ancestorClosedMask(10, 0, parents, full) == 0 &&
              full[0] && full[9],
          "disabled cap opens all joints with no extra ancestors", failures);
    check(ancestorClosedMask(0, 4, nullptr, mask) == 0,
          "empty skeleton handled", failures);

    // ⑥ 统计：一个全量 + 一个裁剪，字节数按 64B/mat4 计。
    SkinningLodStats st;
    resetSkinningLodStats(st);
    check(st.uploads == 0 && st.bytesSaved == 0,
          "reset clears stats", failures);
    noteSkinningUpload(st, 35, 0, 35);
    check(st.uploads == 1 && st.clippedMeshes == 0 &&
              st.jointsWritten == 35 && st.bytesSaved == 0,
          "full upload is not counted as clipping", failures);
    noteSkinningUpload(st, 35, 0, 12);
    check(st.uploads == 2 && st.clippedMeshes == 1 &&
              st.jointsWritten == 47 && st.jointsSkipped == 23 &&
              st.bytesSaved == 23 * 64,
          "partial upload accounts skipped joints and bytes", failures);
    SkinningLodStats st2;
    resetSkinningLodStats(st2);
    noteSkinningUpload(st2, 35, 0, 35);
    noteSkinningUpload(st2, 35, 0, 12);
    check(st2.uploads == st.uploads && st2.bytesSaved == st.bytesSaved &&
              st2.jointsSkipped == st.jointsSkipped,
          "stats accumulation is bit-deterministic", failures);
    // 越界区间必须被夹回 [0,n)，不能因为调用方传脏数据就记出负字节。
    SkinningLodStats st3;
    resetSkinningLodStats(st3);
    noteSkinningUpload(st3, 8, 999, -1);
    check(st3.jointsWritten == 8 && st3.bytesSaved == 0,
          "out-of-order range is clamped to full upload", failures);

    std::printf("SKINLOD-TOTAL pass=%d fail=%d\n", g_pass, failures);
    return failures;
}

}  // namespace render
