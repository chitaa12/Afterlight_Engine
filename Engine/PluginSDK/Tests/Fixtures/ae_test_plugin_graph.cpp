// Copyright (c) 2026 Westward Studio. All Rights Reserved.

// Fixture for the runtime's plugin services tests: an ABI 3 plugin that supplies an animation graph node type through
// "ae.graph.v1". Reports through "ae.report.v1". Plain C ABI only.

#include "ae_graph.h"

#include <cstddef>
#include <cstdio>
#include <cstring>

namespace {

struct ReportService {
    AeServiceHeader header;
    void (*note)(const char* what);
};

const ReportService* g_report = nullptr;
const AeGraphService* g_graph = nullptr;

void Note(const char* what) {
    if (g_report != nullptr && g_report->note != nullptr) {
        g_report->note(what);
    }
}

struct Instance {
    int steps = 0;
    double scale = 1.0;
    char clipText[32] = {};
};

uint32_t CopyReason(const char* text, char* buffer, const uint32_t capacity) {
    const uint32_t needed = static_cast<uint32_t>(std::strlen(text) + 1U);
    if (buffer != nullptr && capacity > 0U) {
        std::snprintf(buffer, capacity, "%s", text);
    }
    return needed;
}

uint32_t Validate(void*, const AeGraphNodeView* node, char* buffer, const uint32_t capacity) {
    char mode[16] = {};
    if (g_graph->settingText(node, "mode", mode, sizeof(mode)) != 0U && std::strcmp(mode, "bad") == 0) {
        return CopyReason("mode bad is not allowed", buffer, capacity);
    }
    return 0U;
}

void* Create(void*, const AeGraphNodeView* node) {
    char name[32] = {};
    g_graph->nodeName(node, name, sizeof(name));
    char line[96];
    std::snprintf(line, sizeof(line), "create %s settings=%u", name, static_cast<unsigned>(g_graph->settingCount(node)));
    Note(line);
    auto* instance = new Instance;
    double scale = 1.0;
    if (g_graph->settingNumber(node, "scale", &scale) == AE_OK) {
        instance->scale = scale;
    }
    return instance;
}

void* Clone(void*, void* instance) {
    return new Instance(*static_cast<Instance*>(instance));
}

void Destroy(void*, void* instance) {
    Note("destroy");
    delete static_cast<Instance*>(instance);
}

int32_t Step(void*, void* raw, const AeGraphStepContext* context, const AeGraphStep* step, AeGraphPlayback* out) {
    auto* instance = static_cast<Instance*>(raw);
    ++instance->steps;
    if (step->structSize >= sizeof(AeGraphStep)) {
        if (step->isLive == 0) {
            Note("preview owner: absent");
        } else {
            char source[96];
            std::snprintf(source, sizeof(source), "live owner %u:%u node %u", static_cast<unsigned>(step->ownerIndex),
                          static_cast<unsigned>(step->ownerGeneration), static_cast<unsigned>(step->graphNodeId));
            Note(source);
        }
    }
    double speed = 0.0;
    float target[3] = {};
    if (g_graph->parameterNumber(context, "speed", &speed) != AE_OK) {
        Note("no speed parameter");
    }
    if (g_graph->parameterVector(context, "target", target) != AE_OK) {
        Note("no target parameter");
    }
    if (step->playing != 0 && step->playingClip == 7U) {
        return 0; // carry on
    }
    out->clip = 7U;
    out->timeSeconds = static_cast<double>(target[0]) + speed * instance->scale + step->deltaSeconds;
    out->speed = 1.5F;
    out->loop = 1;
    out->fadeSeconds = 0.25F;
    return 1;
}

uint32_t Explain(void*, void* raw, char* buffer, const uint32_t capacity) {
    char text[48];
    std::snprintf(text, sizeof(text), "steps %d", static_cast<Instance*>(raw)->steps);
    return CopyReason(text, buffer, capacity);
}

/* Two settings; the choices of "mode" depend on the node's own "scale" (a node with scale above 1 may also be "turbo"). */
uint32_t Describe(void*, const AeGraphNodeView* node, char* buffer, const uint32_t capacity) {
    double scale = 1.0;
    g_graph->settingNumber(node, "scale", &scale);
    char text[256];
    std::snprintf(text, sizeof(text),
                  "number\tscale\tScale\tHow much\t0\t10\t0.5\t1\t\n"
                  "choice\tmode\tMode\t\t\t\t\t0\tslow\tslow\tfast%s\n",
                  scale > 1.0 ? "\tturbo" : "");
    return CopyReason(text, buffer, capacity);
}

const char* const kCapabilities[] = {"ae.runtime.graph"};

int32_t Initialize(const AeHost* host) {
    g_report = static_cast<const ReportService*>(host->getService(host, "ae.report.v1"));
    g_graph = static_cast<const AeGraphService*>(host->getService(host, AE_SERVICE_GRAPH));
    if (g_graph == nullptr) {
        return 1;
    }
    AeGraphNodeType type{};
    type.structSize = static_cast<uint32_t>(offsetof(AeGraphNodeType, flags));
    type.flags = AE_GRAPH_NODE_HIDE_FROM_PALETTE; // Outside the advertised prefix; the host must ignore it.
    type.typeName = "test.fixture_graph";
    type.validate = &Validate;
    type.create = &Create;
    type.clone = &Clone;
    type.destroy = &Destroy;
    type.step = &Step;
    type.explain = &Explain;
    type.describe = &Describe;
    if (g_graph->registerNodeType(host, &type) != AE_OK) {
        return 2;
    }
    Note(g_graph->registerNodeType(host, &type) == AE_ERR_BUSY ? "second register: busy" : "second register: accepted");
    type.typeName = "test.incomplete";
    type.step = nullptr;
    Note(g_graph->registerNodeType(host, &type) == AE_ERR_INVALID_ARGUMENT ? "incomplete: refused" : "incomplete: accepted");
    type.typeName = "test.legacy_graph";
    type.structSize = sizeof(type);
    type.step = &Step;
    type.flags = AE_GRAPH_NODE_HIDE_FROM_PALETTE;
    return g_graph->registerNodeType(host, &type) == AE_OK ? 0 : 3;
}

void Shutdown(const AeHost*) {
    Note("shutdown");
}

const AePluginDescriptor kDescriptor{
    AE_PLUGIN_ABI_VERSION,
    static_cast<uint32_t>(sizeof(AePluginDescriptor)),
    "ae.test-graph",
    "Graph Fixture Plugin",
    1U,
    0U,
    0U,
    0U,
    AE_ENGINE_PROTOCOL_VERSION,
    kCapabilities,
    1U,
    &Initialize,
    &Shutdown,
};

} // namespace

extern "C" AE_PLUGIN_EXPORT const AePluginDescriptor* AeNativePluginEntry() {
    return &kDescriptor;
}
