// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "blueprint_plugin_nodes.h"

#include "blueprint_node_builder.h"

namespace AE::Blueprint::Nodes {

void RegisterPluginBlueprintNodes(std::vector<Asset::BlueprintNodeType>& out) {
    using T = BlueprintNodeBuilder::T;
    using Pin = BlueprintNodeBuilder::Pin;
    BlueprintNodeBuilder b{out};

    b.ValuedAction("plugin_call_command", "Call Plugin Command", "Plugins",
                   {Pin{"Command", T::String, ""}, Pin{"Arguments", T::String, "{}"}},
                   {Pin{"Ok", T::Bool, ""}, Pin{"Answer", T::String, ""}, Pin{"Error", T::String, ""}},
                   {"plugin.call({1}, {2})", "plugin.answer()", "plugin.error()"}, "plugin command json interaction call",
                   "Calls a command a plugin offers by its name (\"plugin.command\") with a JSON object as the arguments; Answer is the JSON it replied");
    b.Pure("plugin_answer_int", "Answer Int", "Plugins", {Pin{"Key", T::String, "id"}}, {Pin{"Value", T::Int, ""}}, {"plugin.answer_int({0})"},
           "plugin command answer json number", "A whole number of the last command's answer (0 when it has none)");
    b.Pure("plugin_answer_float", "Answer Float", "Plugins", {Pin{"Key", T::String, ""}}, {Pin{"Value", T::Float, ""}}, {"plugin.answer_float({0})"},
           "plugin command answer json number", "A number of the last command's answer (0 when it has none)");
    b.Pure("plugin_answer_text", "Answer Text", "Plugins", {Pin{"Key", T::String, ""}}, {Pin{"Text", T::String, ""}}, {"plugin.answer_text({0})"},
           "plugin command answer json text", "A text of the last command's answer (empty when it has none)");
}

} // namespace AE::Blueprint::Nodes
