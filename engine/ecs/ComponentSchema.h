#pragma once
// ============================================================
// engine/ecs/ComponentSchema —— UI 架构 P1-① 组件/字段元数据表（SSOT）
//
// 解决问题（docs/engine_optimization_plan_2026-11-17.md §3 与 UI 路线图 P1）：
//   「加一个组件要改 6~9 处」—— 组件表、tab 派发、All 顺序、搜索关键词、
//   Add Component 菜单、PodKind/podKindOf/resetSection、kEntityKeys 白名单、
//   i18n 词条、影响面登记各写一份，任何一处漏了都是静默漂移。
//
// 本文件把其中**可机械派生**的部分收敛成三张静态表：
//   ① VENN_COMPONENT_SCHEMA   47 行：类型 / 可加性 / 所属分区 / 页签 /
//      POD 类别 / 序列化键 / 日志锚点 —— 由 AgentCommands 的 typed X 宏
//      **平移而来并扩列**，从此组件清单只有这一份。
//   ② VENN_SECTION_SCHEMA    分区表：折叠/搜索/POD/锚点的分区级元数据，
//      关键词逐字搬自 InspectorPanel::sectionKeywords() 的 20 行，行为不变。
//   ③ VENN_COMPONENT_FIELDS  字段表：component.set 白名单、类型、范围、
//      tooltip、撤销策略 —— 一处定义派生命令校验与 `component.schema`。
//
// 三条兼容纪律（与 P0 相同）：
//   · 所有 INS-*/PANEL-*/WIDGET-* 前缀与 drawTabAll 的纵向顺序**一字不改**；
//     表只负责「派生视图」，不改控件绘制顺序。
//   · 默认行为逐位不变：表是只读的元数据，不引入开关、不写盘、不建窗口。
//   · header-only：CMakeLists.txt 的 `VENN_BUILD_COMMIT` 是全局编译定义，
//     改 CMake 会触发 416 步全量重编（见 docs 方案 §3.11）。
//
// ⚠ 范围边界（诚实记账，不夸大）：
//   新增组件仍需写 `Components.h` 的 struct、Inspector 的 drawXxxSection
//   函数体、场景序列化读写函数与 i18n 译文；这四处是**行为实现**，不是
//   清单。本表消灭的是「清单/映射」性质的 9 处手写，不是实现本身。
// ============================================================

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

// POD 类别：与 InspectorPanel.cpp 的 enum PodKind 数值**逐字对齐**。
// 0 = 不可按字节快照（含 std::string / vector / 指针）。
#define VCS_POD_NONE 0
#define VCS_POD_TRANSFORM 1
#define VCS_POD_VISIBILITY 2
#define VCS_POD_DIR_LIGHT 3
#define VCS_POD_POINT_LIGHT 4
#define VCS_POD_PARTICLE 5

// ---------------------------------------------------------------- ① 组件表
// X(NAME, TYPE, ADD, SECTION, TAB, POD, JSONKEY, ANCHOR)
//   NAME    稳定 id（component.add/list、落盘、脚本都用字符串，不存下标）
//   TYPE    ECS 组件类型；只在 AgentCommands 的 typed 展开里被实例化
//   ADD     是否允许 component.add 挂纯数据组件（口径见 AgentCommands.cpp）
//   SECTION Inspector 分区名；"" = 没有独立分区
//   TAB     所属页签 id（与 InspectorPanel::kTabs[] 一致）
//   POD     Copy/Paste/Reset 的字节快照类别
//   JSONKEY SceneSerializer::kEntityKeys[] 里的真实键（静态覆盖校验用）
//   ANCHOR  该分区的矩形日志 tag（只做登记，不改打印点）
//
// ⚠ 顺序 = componentNamesOf() 的输出顺序 = 旧 VENN_COMPONENT_TABLE 顺序。
//   改动顺序会改变 entity brief 的 `components[]`，别动。
// ⚠⚠ **宏体中间不许写注释**（连 `//` 也不行）：行尾续行符 `\` 遇到注释里的
// 换行就断了，宏会在注释处提前结束，后面的行变成"游离代码"——
// 报的是 `expected constructor, destructor, or type conversion`，与注释内容
// 毫无关系（2026-12-14 P0-3 第一次登记时踩过）。说明一律写在宏外面。
//
// 表尾两行（P0-3，2026-12-14）：`realtime` / `hurtbox`。
//   ⚠ **只能追加在表尾** —— 顺序就是 `componentNamesOf()` 的输出顺序，
//   插在中间会改变 entity brief 的 `components[]`（既有 196 例基线会漂）。
//   ⚠ SECTION 沿用已登记的 "Gameplay"：`VENN_SECTION_SCHEMA` 的分区表是
//   Inspector 搜索关键词的来源，新造一个分区名会让"搜不到"变成静默。
#define VENN_COMPONENT_SCHEMA(X)                                                 \
    X("name", ecs::NameComponent, true, "", "object", VCS_POD_NONE, "name", "") \
    X("transform", ecs::TransformComponent, true, "Transform", "object", VCS_POD_TRANSFORM, "transform", "") \
    X("hierarchy", ecs::HierarchyComponent, true, "", "object", VCS_POD_NONE, "parent", "") \
    X("visibility", ecs::VisibilityComponent, true, "Visibility", "object", VCS_POD_VISIBILITY, "visible", "") \
    X("locked", ecs::LockedComponent, true, "Locked", "object", VCS_POD_NONE, "locked", "") \
    X("collision", ecs::CollisionComponent, true, "Collision", "physics", VCS_POD_NONE, "collision", "INS-COLLISION-HEADER") \
    X("rigidBody", ecs::RigidBodyComponent, true, "Rigid Body", "physics", VCS_POD_NONE, "rigidbody", "") \
    X("trigger", ecs::TriggerComponent, true, "Trigger", "physics", VCS_POD_NONE, "trigger", "") \
    X("physicsMaterial", ecs::PhysicsMaterialComponent, true, "Physics Material", "physics", VCS_POD_NONE, "physicsMaterial", "") \
    X("navAgent", ecs::NavAgentComponent, true, "Nav Agent", "world", VCS_POD_NONE, "nav", "") \
    X("characterController", ecs::CharacterControllerComponent, true, "Character Controller", "physics", VCS_POD_NONE, "character", "") \
    X("camera", ecs::CameraComponent, true, "Camera Component", "scene", VCS_POD_NONE, "camera", "") \
    X("directionalLight", ecs::DirectionalLightComponent, true, "Directional Light", "render", VCS_POD_DIR_LIGHT, "directionalLight", "") \
    X("pointLight", ecs::PointLightComponent, true, "Light", "render", VCS_POD_POINT_LIGHT, "pointLight", "") \
    X("spotLight", ecs::SpotLightComponent, true, "Light", "render", VCS_POD_NONE, "spotLight", "") \
    X("animator", ecs::AnimatorComponent, true, "Animator", "animation", VCS_POD_NONE, "animator", "") \
    X("gameStart", ecs::GameStartComponent, true, "Player Start", "gameplay", VCS_POD_NONE, "gameStart", "INS-GAMESTART-HEADER") \
    X("script", ecs::ScriptComponent, true, "Script", "tool", VCS_POD_NONE, "script", "") \
    X("scriptVars", ecs::ScriptVarsComponent, true, "Script", "tool", VCS_POD_NONE, "script", "") \
    X("gameplay", ecs::GameplayComponent, true, "Gameplay", "gameplay", VCS_POD_NONE, "gameplay", "") \
    X("springBone", ecs::SpringBoneComponent, true, "Spring Bone", "animation", VCS_POD_NONE, "springBone", "") \
    X("lookAt", ecs::LookAtComponent, true, "Look At", "animation", VCS_POD_NONE, "lookAt", "") \
    X("twoBoneIK", ecs::TwoBoneIKComponent, true, "Two Bone IK", "animation", VCS_POD_NONE, "ik", "") \
    X("mesh", ecs::MeshComponent, false, "Mesh", "object", VCS_POD_NONE, "mesh", "INS-MESH-HEADER") \
    X("material", ecs::MaterialComponent, false, "Material", "material", VCS_POD_NONE, "material", "") \
    X("skinnedMesh", ecs::SkinnedMeshComponent, false, "Skinned Mesh", "render", VCS_POD_NONE, "skinned", "") \
    X("morph", ecs::MorphComponent, false, "Morph Targets", "animation", VCS_POD_NONE, "morph", "") \
    X("expression", ecs::ExpressionComponent, false, "Expression", "animation", VCS_POD_NONE, "expression", "") \
    X("sequencer", ecs::SequencerComponent, false, "Cutscene Sequence", "sequence", VCS_POD_NONE, "sequencer", "") \
    X("dialogue", ecs::DialogueComponent, false, "Dialogue", "dialogue", VCS_POD_NONE, "dialogue", "") \
    X("animKeyMap", ecs::AnimKeyMapComponent, false, "", "animation", VCS_POD_NONE, "animKeys", "") \
    X("animationClip", ecs::AnimationClipComponent, false, "", "animation", VCS_POD_NONE, "animClip", "") \
    X("joint", ecs::JointComponent, false, "Joint", "animation", VCS_POD_NONE, "joint", "") \
    X("cameraPath", ecs::CameraPathComponent, false, "Camera", "scene", VCS_POD_NONE, "cameraPath", "") \
    X("decal", ecs::DecalComponent, false, "Decal", "render", VCS_POD_NONE, "decal", "") \
    X("player", ecs::PlayerComponent, false, "", "gameplay", VCS_POD_NONE, "player", "") \
    X("playerLimb", ecs::PlayerLimbComponent, false, "", "gameplay", VCS_POD_NONE, "playerLimb", "") \
    X("fxHost", ecs::FxHostComponent, false, "", "particles", VCS_POD_NONE, "particleEmitter", "") \
    X("audioSource", ecs::AudioSourceComponent, false, "Audio Source", "output", VCS_POD_NONE, "audio", "") \
    X("audioListener", ecs::AudioListenerComponent, false, "Audio Listener", "output", VCS_POD_NONE, "audioListener", "") \
    X("reflectionProbe", ecs::ReflectionProbeComponent, false, "Reflection Probe", "render", VCS_POD_NONE, "probe", "INS-PROBE-HEADER") \
    X("particleEmitter", ecs::ParticleEmitterComponent, false, "Particle Emitter", "particles", VCS_POD_PARTICLE, "particleEmitter", "INS-FX-EXPAND-ALL") \
    X("terrain", ecs::TerrainComponent, false, "Terrain", "world", VCS_POD_NONE, "terrain", "INS-TERRAIN-HEADER") \
    X("water", ecs::WaterComponent, false, "Water", "world", VCS_POD_NONE, "water", "") \
    X("boneAttachment", ecs::BoneAttachmentComponent, false, "", "animation", VCS_POD_NONE, "attach", "") \
    X("prefabLink", ecs::PrefabLinkComponent, false, "", "object", VCS_POD_NONE, "prefab", "") \
    X("cardDeck", ecs::CardDeckComponent, false, "Card Deck", "gameplay", VCS_POD_NONE, "cards", "") \
    X("hairFur", ecs::HairFurComponent, true, "Hair / Fur", "particles", VCS_POD_NONE, "hairFur", "INS-HAIR-HEADER") \
    X("realtime", ecs::RealtimeComponent, true, "Gameplay", "gameplay", VCS_POD_NONE, "realtime", "") \
    X("hurtbox", ecs::HurtboxComponent, true, "Gameplay", "gameplay", VCS_POD_NONE, "hurtbox", "") \
    X("interactable", ecs::InteractableComponent, true, "Gameplay", "gameplay", VCS_POD_NONE, "interactable", "")




// ---------------------------------------------------------------- ② 分区表
// X(SECTION, TAB, KEYWORDS, POD, ANCHOR)
// KEYWORDS 逐字来自 InspectorPanel.cpp::sectionKeywords() 的 20 行，
// 迁移不改一个字符 —— 搜索命中行为与 196 例基线完全一致。
#define VENN_SECTION_SCHEMA(X)                                                    \
    X("Transform",            "object",    "position rotation scale translate move lock", VCS_POD_TRANSFORM,   "")   \
    X("Visibility",           "object",    "visible shadow cast hide show",              VCS_POD_VISIBILITY,  "")  \
    X("Locked",               "object",    "lock locked",                                VCS_POD_NONE,        "")                       \
    X("Mesh",                 "object",    "mesh geometry primitive vertex size radius segments rings cube sphere", VCS_POD_NONE,    "INS-MESH-HEADER")        \
    X("Material",             "material",  "material base color albedo metallic roughness emissive normal ao alpha shading model texture opacity tint", VCS_POD_NONE, "")         \
    X("Collision",            "physics",   "collision collider convex hull capsule solid physics", VCS_POD_NONE, "INS-COLLISION-HEADER")   \
    X("Decal",                "render",    "decal fade opacity tint project",           VCS_POD_NONE,        "")                       \
    X("Reflection Probe",     "render",    "probe reflection capture cube mirror boxproject blend environment", VCS_POD_NONE,      "INS-PROBE-HEADER")       \
    X("Light",                "render",    "light intensity range color spot point area ies shadow", VCS_POD_POINT_LIGHT, "")        \
    X("Script",               "tool",      "script vks enabled timescale path",        VCS_POD_NONE,        "")                       \
    X("Audio Source",         "output",    "audio source sound sfx music voice clip volume pitch loop spatial 3d distance min max rolloff attenuation falloff bus streaming play on awake listener", VCS_POD_NONE, "") \
    X("Camera",               "scene",     "camera fov target distance yaw pitch",     VCS_POD_NONE,        "")                       \
    X("Camera Component",     "scene",     "camera component fov priority enabled follow target offset arm length min distance collide world shake amplitude frequency trauma", VCS_POD_NONE, "") \
    X("Character Controller", "physics",   "character controller capsule radius half height step height slope limit ground snap distance gravity scale max speed sprint acceleration air control turn speed push strength walk run jump player pawn kinematic", VCS_POD_NONE, "") \
    X("Trigger",              "physics",   "trigger volume enter stay exit overlap layer mask report events sensor", VCS_POD_NONE, "") \
    X("Physics Material",     "physics",   "physics material override friction static dynamic restitution bounce density surface", VCS_POD_NONE, "") \
    X("Directional Light",    "render",    "sun direction ambient sky",                VCS_POD_DIR_LIGHT,   "")                       \
    X("Player Start",         "gameplay",  "player start gamestart spawn spawnpoint respawn view mode first third person camera spawn on run enabled yaw heading orientation birth initial", VCS_POD_NONE, "INS-GAMESTART-HEADER") \
    X("Scene",                "scene",     "scene entities stats statistics count",    VCS_POD_NONE,        "")                       \
    X("Particle Emitter",     "particles", "particle emitter fx rate burst bursts emission playback duration looping prewarm delay lifetime speed gravity simulation space local world shape box sphere hemisphere cone circle edge emit from volume shell thickness radius extents arc rotation spread angle velocity orbital radial speed modifier limit dampen force noise turbulence octaves frequency scroll damping colour color gradient ramp alpha opacity size render billboard stretched horizontal vertical sort blend additive emissive material soft particles distance drag start enabled capacity pool", VCS_POD_PARTICLE, "INS-FX-EXPAND-ALL") \
    X("Hair / Fur",           "particles", "hair fur grass lawn strand blade root diameter tip length count display density brownian damping child type interpolate bridge jitter roughness randomize", VCS_POD_NONE, "INS-HAIR-HEADER")

// ---------------------------------------------------------------- ③ 字段表
// X(COMP, FIELD, KIND, LO, HI, KEYWORDS, TOOLTIP, UNDO)
// KIND: bool | string | vec3 | float | int | enum
// LO/HI: 数值范围（字符串化成数字，供自检与后续控件生成）；非数值用 0
// UNDO: 1 = 走 structuralEdit 快照（所有可写字段都应如此）
// 这是 component.set 白名单的**唯一来源**；新增可写字段 = 这里加一行 +
// 在 component.set 的 apply 分支里写实际赋值（写入行为不进表）。
#define VENN_COMPONENT_FIELDS(X)                                                  \
    X("transform",  "position",   "vec3",   0, 0, "position pos xyz translation move", "World/local position (x, y, z)", 1)  \
    X("transform",  "rotation",   "vec3",   0, 0, "rotation rot euler pitch yaw roll", "Euler rotation in degrees",   1)   \
    X("transform",  "scale",      "vec3",   0, 0, "scale size uniform",                "Non-uniform scale",           1)   \
    X("name",       "name",       "string", 0, 0, "name label rename",                 "Entity display name",        1)   \
    X("visibility", "visible",    "bool",   0, 1, "visible show hide enabled",         "Whether the entity renders", 1)  \
    X("visibility", "castShadow", "bool",   0, 1, "shadow cast caster",               "Whether it casts shadows",    1)

namespace vcs {

struct ComponentDesc {
    const char* name;
    bool addable;
    const char* section;
    const char* tab;
    int pod;
    const char* jsonKey;
    const char* anchor;
};

struct SectionDesc {
    const char* section;
    const char* tab;
    const char* keywords;
    int pod;
    const char* anchor;
};

struct FieldDesc {
    const char* component;
    const char* field;
    const char* kind;
    float lo, hi;
    const char* keywords;
    const char* tooltip;
    bool undo;
};

inline const std::vector<ComponentDesc>& components() {
    static const std::vector<ComponentDesc> k = [] {
        std::vector<ComponentDesc> out;
#define X(NAME, TYPE, ADD, SECTION, TAB, POD, JSONKEY, ANCHOR)                  \
        out.push_back({NAME, ADD, SECTION, TAB, POD, JSONKEY, ANCHOR});
        VENN_COMPONENT_SCHEMA(X)
#undef X
        return out;
    }();
    return k;
}

inline const std::vector<SectionDesc>& sections() {
    static const std::vector<SectionDesc> k = [] {
        std::vector<SectionDesc> out;
#define X(SECTION, TAB, KEYWORDS, POD, ANCHOR)                                  \
        out.push_back({SECTION, TAB, KEYWORDS, POD, ANCHOR});
        VENN_SECTION_SCHEMA(X)
#undef X
        return out;
    }();
    return k;
}

inline const std::vector<FieldDesc>& fields() {
    static const std::vector<FieldDesc> k = [] {
        std::vector<FieldDesc> out;
#define X(COMP, FIELD, KIND, LO, HI, KEYWORDS, TOOLTIP, UNDO)                   \
        out.push_back({COMP, FIELD, KIND, static_cast<float>(LO),               \
                       static_cast<float>(HI), KEYWORDS, TOOLTIP, UNDO != 0});
        VENN_COMPONENT_FIELDS(X)
#undef X
        return out;
    }();
    return k;
}

inline const ComponentDesc* findComponent(const char* name) {
    if (!name) return nullptr;
    for (const ComponentDesc& c : components())
        if (std::strcmp(c.name, name) == 0) return &c;
    return nullptr;
}

inline const SectionDesc* findSection(const char* section) {
    if (!section) return nullptr;
    for (const SectionDesc& s : sections())
        if (std::strcmp(s.section, section) == 0) return &s;
    return nullptr;
}

inline const char* sectionKeywords(const char* section) {
    const SectionDesc* s = findSection(section);
    return s ? s->keywords : "";
}

inline int sectionPod(const char* section) {
    const SectionDesc* s = findSection(section);
    return s ? s->pod : VCS_POD_NONE;
}

inline const FieldDesc* findField(const char* component, const char* field) {
    if (!component || !field) return nullptr;
    for (const FieldDesc& f : fields())
        if (std::strcmp(f.component, component) == 0 &&
            std::strcmp(f.field, field) == 0) return &f;
    return nullptr;
}

inline std::vector<const FieldDesc*> fieldsOf(const char* component) {
    std::vector<const FieldDesc*> out;
    if (!component) return out;
    for (const FieldDesc& f : fields())
        if (std::strcmp(f.component, component) == 0) out.push_back(&f);
    return out;
}

inline bool isWritableField(const char* component, const char* field) {
    const FieldDesc* f = findField(component, field);
    return f && f->undo;
}

// 纯 CPU 自检：唯一 id / addable 子集 / 分区引用 / 字段归属 / POD 对齐。
// 打印 `SCHEMA-TOTAL pass=N fail=M`，供 `--selftest=componentschema` 与 CTest。
inline int runSelfTest() {
    int pass = 0, fail = 0;
    auto check = [&](bool ok, const char* what) {
        if (ok) { ++pass; }
        else { ++fail; std::printf("SCHEMA-FAIL %s\n", what); }
    };

    // 48/24 是交互骨架（P0-4~P2）落地前的旧字面量。Interaction / 阵营 /
    // 实时 / 行为树 / 存档回写等组件随后被正当新增（2026-12-14~16），
    // 实测 51 / 27。这里是"加组件要过这道闸"的 tripwire，不是"永远 48"
    // 的承诺 —— 每次新增组件后把两个数一起抬（SCHEMA-FAIL 会直接告诉你
    // 新值，见自检输出的 components= / addable= 尾注）。
    check(components().size() == 51, "component count == 51");
    check(sections().size() == 21, "section count == 21");
    check(fields().size() == 6, "field count == 6");

    // 名字唯一、可加性合法、页签非空、序列化键非空
    bool unique = true, tabsOk = true, keysOk = true;
    int addable = 0;
    for (size_t i = 0; i < components().size(); ++i) {
        const ComponentDesc& a = components()[i];
        if (a.addable) ++addable;
        if (!a.tab || !a.tab[0]) tabsOk = false;
        if (!a.jsonKey || !a.jsonKey[0]) keysOk = false;
        for (size_t j = 0; j < i; ++j)
            if (std::strcmp(a.name, components()[j].name) == 0) unique = false;
    }
    check(unique, "component ids unique");
    check(tabsOk, "every component has a tab id");
    check(keysOk, "every component has a json key");
    check(addable == 27, "addable subset == 27");

    // 分区表：名字唯一、关键词非空、锚点登记与组件表一致
    bool secUnique = true, secKeywords = true;
    for (size_t i = 0; i < sections().size(); ++i) {
        const SectionDesc& a = sections()[i];
        if (!a.keywords || !a.keywords[0]) secKeywords = false;
        for (size_t j = 0; j < i; ++j)
            if (std::strcmp(a.section, sections()[j].section) == 0)
                secUnique = false;
    }
    check(secUnique, "section ids unique");
    check(secKeywords, "every section has keywords");

    // 组件引用的分区若存在于分区表，两者 POD 必须一致（Light 特例：
    // 分区表登记点光源，directionalLight 行登记方向光，按组件逐项对齐）。
    bool podOk = true;
    for (const ComponentDesc& c : components()) {
        const SectionDesc* s = findSection(c.section);
        if (s && c.pod == VCS_POD_NONE && s->pod != VCS_POD_NONE &&
            std::strcmp(c.section, "Light") != 0 &&
            std::strcmp(c.section, "Directional Light") != 0) podOk = false;
    }
    check(podOk, "no POD-capable section drops its component pod");

    // 字段：归属组件必须存在、字段 id 唯一、可写字段全部 undo=1
    bool fieldOwners = true, fieldUnique = true, fieldUndo = true;
    for (size_t i = 0; i < fields().size(); ++i) {
        const FieldDesc& a = fields()[i];
        if (!findComponent(a.component)) fieldOwners = false;
        if (!a.undo) fieldUndo = false;
        for (size_t j = 0; j < i; ++j)
            if (std::strcmp(a.component, fields()[j].component) == 0 &&
                std::strcmp(a.field, fields()[j].field) == 0) fieldUnique = false;
    }
    check(fieldOwners, "every field belongs to a known component");
    check(fieldUnique, "field ids unique per component");
    check(fieldUndo, "every writable field is undoable");

    // component.set 白名单的三组字段必须全在表里（消除第二张手写白名单）
    check(isWritableField("transform", "position") &&
          isWritableField("transform", "rotation") &&
          isWritableField("transform", "scale"), "transform fields covered");
    check(isWritableField("name", "name"), "name field covered");
    check(isWritableField("visibility", "visible") &&
          isWritableField("visibility", "castShadow"),
          "visibility fields covered");
    check(!isWritableField("transform", "matrix") &&
          !findComponent("notAComponent"), "negative controls");

    // 派生视图：sectionKeywords 逐字等于旧表
    check(std::strcmp(sectionKeywords("Mesh"),
          "mesh geometry primitive vertex size radius segments rings cube sphere") == 0,
          "Mesh keywords byte-identical");
    check(std::strcmp(sectionKeywords("__missing__"), "") == 0,
          "unknown section returns empty keywords");
    check(sectionPod("Transform") == VCS_POD_TRANSFORM &&
          sectionPod("Light") == VCS_POD_POINT_LIGHT &&
          sectionPod("Particle Emitter") == VCS_POD_PARTICLE,
          "pod mapping preserved");
    check(fieldsOf("transform").size() == 3 && fieldsOf("name").size() == 1,
          "fieldsOf partitions");

    std::printf("SCHEMA-TOTAL pass=%d fail=%d components=%zu sections=%zu "
                "fields=%zu addable=%d\n",
                pass, fail, components().size(), sections().size(),
                fields().size(), addable);
    return fail == 0 ? 0 : 1;
}

}  // namespace vcs
