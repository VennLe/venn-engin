#include "rhi/Pipeline.h"
#include "rhi/Device.h"
#include "rhi/PipelineCache.h"   // P1：磁盘持久化 cache

#include <algorithm>

namespace rhi {

VkPipelineLayout createPipelineLayout(Device& device, const PipelineDesc& desc) {
    VkPipelineLayoutCreateInfo ci{};
    ci.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    ci.setLayoutCount = static_cast<uint32_t>(desc.setLayouts.size());
    ci.pSetLayouts = desc.setLayouts.empty() ? nullptr : desc.setLayouts.data();
    ci.pushConstantRangeCount = desc.pushConstant.size > 0 ? 1 : 0;
    ci.pPushConstantRanges =
        desc.pushConstant.size > 0 ? &desc.pushConstant : nullptr;
    VkPipelineLayout out = VK_NULL_HANDLE;
    VK_CHECK(vkCreatePipelineLayout(device.get(), &ci, nullptr, &out));
    return out;
}

Pipeline::Pipeline(Device& device, const PipelineDesc& desc) : m_device(device) {
    VkDevice dev = m_device.get();

    VkShaderModule vert = createShaderModule(device, desc.vertSpv);
    VkShaderModule frag = createShaderModule(device, desc.fragSpv);

    VkPipelineShaderStageCreateInfo stages[2]{};
    stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = vert;
    stages[0].pName = "main";
    stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = frag;
    stages[1].pName = "main";

    VkPipelineVertexInputStateCreateInfo vertexInput{};
    vertexInput.sType =
        VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
    vertexInput.vertexBindingDescriptionCount =
        static_cast<uint32_t>(desc.vertexBindings.size());
    vertexInput.pVertexBindingDescriptions = desc.vertexBindings.data();
    vertexInput.vertexAttributeDescriptionCount =
        static_cast<uint32_t>(desc.vertexAttributes.size());
    vertexInput.pVertexAttributeDescriptions = desc.vertexAttributes.data();

    VkPipelineInputAssemblyStateCreateInfo inputAssembly{};
    inputAssembly.sType =
        VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
    inputAssembly.topology = desc.topology;
    inputAssembly.primitiveRestartEnable = VK_FALSE;

    // 动态视口/剪刀
    VkPipelineViewportStateCreateInfo viewportState{};
    viewportState.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
    viewportState.viewportCount = 1;
    viewportState.scissorCount = 1;

    VkPipelineRasterizationStateCreateInfo raster{};
    raster.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
    raster.depthClampEnable = VK_FALSE;
    raster.rasterizerDiscardEnable = VK_FALSE;
    raster.polygonMode = desc.polygonMode;
    raster.cullMode = desc.cullMode;
    raster.frontFace = desc.frontFace;
    raster.depthBiasEnable = desc.depthBiasEnable ? VK_TRUE : VK_FALSE;
    raster.depthBiasConstantFactor = desc.depthBiasConstant;
    raster.depthBiasSlopeFactor = desc.depthBiasSlope;
    raster.lineWidth = 1.0f;

    VkPipelineMultisampleStateCreateInfo multisample{};
    multisample.sType =
        VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
    multisample.rasterizationSamples = desc.samples;
    multisample.sampleShadingEnable = VK_FALSE;
    // Alpha-to-coverage：只在 MSAA 下有效（enableAlphaToCoverage 还要看
    // 设备特性，Intel Iris Xe 支持；不支持时这里为 false 即"没说"）。
    // 未开 MSAA 时 desc.alphaToCoverage 由调用方保证为 false（见
    // VariantPipelines::applyKeywordState 的说明）。
    multisample.alphaToCoverageEnable =
        desc.alphaToCoverage ? VK_TRUE : VK_FALSE;

    VkPipelineDepthStencilStateCreateInfo depthStencil{};
    depthStencil.sType =
        VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
    depthStencil.depthTestEnable = desc.depthTest ? VK_TRUE : VK_FALSE;
    depthStencil.depthWriteEnable = desc.depthWrite ? VK_TRUE : VK_FALSE;
    depthStencil.depthCompareOp = VK_COMPARE_OP_LESS_OR_EQUAL;
    depthStencil.depthBoundsTestEnable = VK_FALSE;
    depthStencil.stencilTestEnable = VK_FALSE;

    // ⚠ 这里必须是一个**数组**，不能是"一个对象 + attachmentCount=N"。
    // 多颜色附件（MRT，R4-4 的 DBuffer 就是 3 个）时，驱动会按
    // attachmentCount 去读 pAttachments 的后续元素 —— 只给一个元素就是
    // 越界读栈（轻则混合状态错乱，重则验证层直接报错）。
    // 我们的用法里所有附件共用同一套混合规则，所以照抄 desc 填满即可。
    // 上限 8：本引擎最多用到 3 个（DBuffer），留一倍余量。
    constexpr uint32_t kMaxBlendAttachments = 8;
    VkPipelineColorBlendAttachmentState blendAttachments[kMaxBlendAttachments]{};
    for (uint32_t i = 0; i < kMaxBlendAttachments; ++i) {
        auto& a = blendAttachments[i];
        // 不透明默认关闭混合；透明材质 / DBuffer 打开混合
        a.blendEnable = desc.blendEnable ? VK_TRUE : VK_FALSE;
        a.srcColorBlendFactor = desc.srcColorBlendFactor;
        a.dstColorBlendFactor = desc.dstColorBlendFactor;
        a.colorBlendOp = desc.colorBlendOp;
        a.srcAlphaBlendFactor = desc.srcAlphaBlendFactor;
        a.dstAlphaBlendFactor = desc.dstAlphaBlendFactor;
        a.alphaBlendOp = desc.alphaBlendOp;
        a.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                           VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    }

    VkPipelineColorBlendStateCreateInfo blend{};
    blend.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
    blend.logicOpEnable = VK_FALSE;
    // colorAttachmentCount == 0 → depth-only 管线，颜色混合状态必须为空
    const uint32_t nBlend = std::min(desc.colorAttachmentCount,
                                     kMaxBlendAttachments);
    blend.attachmentCount = desc.colorAttachmentCount;
    blend.pAttachments = nBlend > 0 ? blendAttachments : nullptr;

    VkDynamicState dynStates[] = {VK_DYNAMIC_STATE_VIEWPORT,
                                  VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dynamic{};
    dynamic.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
    dynamic.dynamicStateCount = 2;
    dynamic.pDynamicStates = dynStates;

    // 管线布局：变体族会传 sharedLayout 进来共用一份（Pipeline 不拥有它，
    // 析构时也不销毁）；没传就自己建一份并持有。
    if (desc.sharedLayout != VK_NULL_HANDLE) {
        m_layout = desc.sharedLayout;
        m_ownsLayout = false;
    } else {
        m_layout = createPipelineLayout(device, desc);
        m_ownsLayout = true;
    }

    VkGraphicsPipelineCreateInfo ci{};
    ci.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    ci.stageCount = 2;
    ci.pStages = stages;
    ci.pVertexInputState = &vertexInput;
    ci.pInputAssemblyState = &inputAssembly;
    ci.pViewportState = &viewportState;
    ci.pRasterizationState = &raster;
    ci.pMultisampleState = &multisample;
    ci.pDepthStencilState = &depthStencil;
    ci.pColorBlendState = &blend;
    ci.pDynamicState = &dynamic;
    ci.layout = m_layout;
    ci.renderPass = desc.renderPass;
    ci.subpass = desc.subpass;

    // P1：传入进程级持久化 cache（VK_NULL_HANDLE = 本次不启用，行为与
    // P1 之前逐位一致）。创建成功后标脏，退出时由 Device 析构统一落盘。
    const VkPipelineCache cache = pipelineCacheFor(m_device);
    VK_CHECK(vkCreateGraphicsPipelines(dev, cache, 1, &ci, nullptr,
                                       &m_pipeline));
    PipelineCacheStore::get().notePipelineCreated(dev);

    vkDestroyShaderModule(dev, vert, nullptr);
    vkDestroyShaderModule(dev, frag, nullptr);
}

Pipeline::~Pipeline() {
    if (m_pipeline != VK_NULL_HANDLE) {
        vkDestroyPipeline(m_device.get(), m_pipeline, nullptr);
        m_pipeline = VK_NULL_HANDLE;
    }
    // sharedLayout 是借来的（调用方负责销毁）—— 只清句柄，不动资源。
    if (m_layout != VK_NULL_HANDLE) {
        if (m_ownsLayout) {
            vkDestroyPipelineLayout(m_device.get(), m_layout, nullptr);
        }
        m_layout = VK_NULL_HANDLE;
    }
}

VkShaderModule Pipeline::createShaderModule(Device& device,
                                            const std::vector<char>& code) {
    VkShaderModuleCreateInfo ci{};
    ci.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    ci.codeSize = code.size();
    ci.pCode = reinterpret_cast<const uint32_t*>(code.data());
    VkShaderModule module = VK_NULL_HANDLE;
    VK_CHECK(vkCreateShaderModule(device.get(), &ci, nullptr, &module));
    return module;
}

} // namespace rhi
