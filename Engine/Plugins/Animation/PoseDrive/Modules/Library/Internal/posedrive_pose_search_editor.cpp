// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "posedrive_pose_search_editor.h"
#include "posedrive_preview_trajectory.h"
#include "posedrive_replay_costs.h"

#include "posedrive_ae_clip.h"
#include "posedrive_editor_io.h"
#include "posedrive_search.h"

#include <algorithm>
#include <cstdio>
#include <cmath>
#include <map>
#include <optional>
#include <utility>

namespace AE::PoseDrive {
namespace {
ae::Slot Center() { return ae::Slot::Aligned(AE_ALIGN_START, AE_ALIGN_CENTER); }
ae::Widget Dim(const std::string& text) { auto w=ae::Label(text);w.Font("small").Color("dim");return w; }
ae::Widget Heading(const std::string& text) { auto w=ae::Label(text);w.Font("semibold");return w; }
ae::Widget Row(const std::string& name,const ae::Widget& field) {
    auto row=ae::HBox(8.0);auto label=ae::Label(name);label.FixedWidth(100.0).Color("dim");
    row.Add(label,Center());row.Add(field,ae::Slot::Fill().Stretch(1.0F));return row;
}
const std::vector<const char*>& ReplayTrackNames() {
    static const std::vector<const char*> names{"Character", "    Animation clip", "    Pose Search"};
    return names;
}
std::vector<AeUiTimelineTrack> ReplayTrackHierarchy() {
    return {{sizeof(AeUiTimelineTrack), "character", "Character", -1, 1},
            {sizeof(AeUiTimelineTrack), "anim_graph", "AnimGraph", 0, 1},
            {sizeof(AeUiTimelineTrack), "search", "Pose Search", 1, 1},
            {sizeof(AeUiTimelineTrack), "clips", "Animation clips", 2, 0}};
}
void ClearReplayTimeline(const ae::Timeline& timeline) {
    if (ae::Timeline::SupportsHierarchy()) timeline.Hierarchy(0.0, 0.0, ReplayTrackHierarchy(), {});
    else timeline.Tracks(0.0, 0.0, ReplayTrackNames(), {});
}
std::string TimeText(double value) { char b[40];std::snprintf(b,sizeof(b),"%.2f s",value);return b; }
template<class F> auto Guard(std::weak_ptr<PoseSearchEditor> weak,F fn) {
    return [weak,fn=std::move(fn)](auto&&... args) {
        if(auto self=weak.lock()) fn(*self,std::forward<decltype(args)>(args)...);
    };
}
template<class F> auto CellTextGuard(std::weak_ptr<PoseSearchEditor> weak,F fn) {
    return [weak,fn=std::move(fn)](int row,int column)->std::string {
        if(auto self=weak.lock()) return fn(*self,row,column);
        return {};
    };
}
struct OpenWindow { std::shared_ptr<PoseSearchEditor> editor; ae::Window window; };
std::map<std::string,OpenWindow>& Windows(){static std::map<std::string,OpenWindow> value;return value;}
std::vector<std::shared_ptr<PoseSearchEditor>>& Closed(){static std::vector<std::shared_ptr<PoseSearchEditor>> value;return value;}
void Close(const std::string& path){auto i=Windows().find(path);if(i==Windows().end())return;i->second.window.Close();Closed().push_back(std::move(i->second.editor));Windows().erase(i);}
}

PoseSearchEditor::PoseSearchEditor(std::string path) : m_path(std::move(path)), m_document(MakeEditorIo()) {}

bool PoseSearchEditor::Start() {
    const DocumentResult result=m_document.Open(PathFromUtf8(m_path));
    if(!result.IsOk()){m_error=result.message;return false;}
    for(std::size_t i=0;i<m_document.Clips().size();++i) {
        if(m_document.Clips()[i].enabled&&!m_document.Clips()[i].missing){m_selected=static_cast<int>(i);break;}
    }
    return true;
}

ae::Widget PoseSearchEditor::Toolbar(){auto toolbar=BuildToolbar();m_shownRevision=0;Refresh();return toolbar;}

ae::Widget PoseSearchEditor::Body() {
    auto root=ae::VBox();
    const auto weak = weak_from_this();
    m_authoring = ae::VBox(4.0);
    m_clipPages = ae::Stack();
    m_clipPages.Add(BuildClipList());
    m_clipPages.Add(BuildTagInspector());
    m_movement = std::make_shared<MovementPane>(m_document, Guard(weak, [](PoseSearchEditor& self) { self.Changed(); }));
    m_movementPage = ae::Panel().Add(m_movement->Build());
#ifdef __ANDROID__
    m_pageTabs = ae::Segmented({"Clips", "Inspect", "Preview", "Movement"}, 0);
    m_clipPages.Add(BuildPreview());
    m_browse = m_clipPages;
#else
    m_pageTabs = ae::Segmented({"Clips", "Inspect", "Movement"}, 0);
    m_browse = ae::SplitH();
    m_browse.Add(ae::Panel().Add(m_clipPages), ae::Slot::Pane(340.0F, 200.0F));
    m_browse.Add(ae::Panel().Add(BuildPreview()), ae::Slot::Pane(0.0F, 240.0F).Stretch(1.0F));
#endif
    m_pageTabs.OnChanged(Guard(weak, [](PoseSearchEditor& self, const ae::Event& e) { self.ShowAuthoringPage(e.row); }));
    m_authoring.Add(m_pageTabs);
    m_authoring.Add(m_browse, ae::Slot::Fill());
    m_authoring.Add(m_movementPage, ae::Slot::Fill());
    ShowAuthoringPage(0);
    root.Add(m_authoring,ae::Slot::Fill());
    m_livePane = BuildLiveTrace();
    m_livePane.Visible(false);
    root.Add(m_livePane,ae::Slot::Fill());
    m_status=Dim("");
    root.Add(m_status);
    Refresh();
    if (m_selected >= 0) {
#ifndef __ANDROID__
        LoadPreview();
#endif
        RefreshTags();
    }
    return root;
}

void PoseSearchEditor::ShowAuthoringPage(const int page) {
#ifdef __ANDROID__
    constexpr int movement = 3;
#else
    constexpr int movement = 2;
#endif
    m_authoringPage = std::clamp(page, 0, movement);
    const bool editMovement = m_authoringPage == movement;
    m_pageTabs.Selected(m_authoringPage);
    m_movementPage.Visible(editMovement);
    m_browse.Visible(!editMovement);
    if (!editMovement) m_clipPages.Selected(m_authoringPage);
#ifdef __ANDROID__
    if ((m_authoringPage == 1 || m_authoringPage == 2) && m_selected >= 0 && m_selected != m_loadedAuthoringRow) LoadPreview();
#endif
    RefreshWorkspaceViewVisibility();
    m_ticked = false; // no catch-up from time spent on another page
}

ae::Widget PoseSearchEditor::BuildToolbar() {
    auto row=ae::HBox(4.0);row.Padding(4.0);auto weak=weak_from_this();
    m_save=ae::ToolButton("save","Save movement and database settings","Save");
    m_save.OnClick(Guard(weak,[](PoseSearchEditor& self){self.Save();}));row.Add(m_save,Center());
    m_undo=ae::ToolButton("undo","Undo");m_undo.OnClick(Guard(weak,[](PoseSearchEditor& self){if(self.m_document.Undo())self.Changed();}));row.Add(m_undo,Center());
    m_redo=ae::ToolButton("redo","Redo");m_redo.OnClick(Guard(weak,[](PoseSearchEditor& self){if(self.m_document.Redo())self.Changed();}));row.Add(m_redo,Center());
    row.Add(ae::Separator(),ae::Slot::Pad(4.0F));
    m_liveToggle = ae::ToolButton("search","Inspect decisions from a running Animation Graph","Live Trace");
    m_liveToggle.OnClick(Guard(weak,[](PoseSearchEditor& self){ self.ShowLiveTrace(!self.m_showLiveTrace); }));
    row.Add(m_liveToggle,Center());
    return row;
}

ae::Widget PoseSearchEditor::BuildClipList() {
    auto col=ae::VBox(5.0);col.Padding(8.0);
    col.Add(Heading("Database Animations"));
    m_clipSummary=Dim("");
    col.Add(m_clipSummary);
    m_clips.Columns({{"clip","Animation",180.0F,80.0F,AE_ALIGN_START},
                     {"tags","Tags",160.0F,70.0F,AE_ALIGN_START},
                     {"state","Search",60.0F,45.0F,AE_ALIGN_START}});
    const auto weak=weak_from_this();
    m_clips.Cells(CellTextGuard(weak,[](PoseSearchEditor& self,int row,int column)->std::string {
        const auto& clips=self.m_document.Clips();
        if(row<0||row>=static_cast<int>(clips.size()))return{};
        const auto& clip=clips[static_cast<std::size_t>(row)];
        if(column==0)return clip.name;
        if(column==1){std::string tags;for(const auto& tag:clip.tags)tags+=(tags.empty()?"":", ")+tag;return tags;}
        return clip.enabled?"On":"Off";
    }));
    m_clips.OnSelect(Guard(weak, [](PoseSearchEditor& self) {
        const auto rows = self.m_clips.Selection();
        if (!rows.empty() && rows.front() != self.m_selected) self.SelectClip(rows.front());
    }));
    m_clips.OnActivate(Guard(weak, [](PoseSearchEditor& self, const ae::Event&) { self.PreviewSelection(); }));
    col.Add(m_clips,ae::Slot::Fill());
    auto preview=ae::Button("Open clip preview","play");
    preview.MinHeight(38);
    preview.OnClick(Guard(weak,[](PoseSearchEditor& self){self.PreviewSelection();}));
    col.Add(preview);
    return col;
}

ae::Widget PoseSearchEditor::BuildPreview() {
    auto col=ae::VBox();
    if(m_view)col.Add(m_view.GetWidget(),ae::Slot::Fill());
    else col.Add(Dim("The viewport service is unavailable."),ae::Slot::Fill());
    auto overlays = ae::HBox(10.0);
    overlays.Padding(6.0);
    m_trajectoryBox = ae::CheckBox("Trajectory", true);
    m_trajectoryBox.Enabled(m_view.SupportsLines());
    m_trajectoryBox.Tooltip("Show trajectory position and facing at the Schema's sample times");
    m_bonesBox = ae::CheckBox("Bones", true);
    overlays.Add(m_trajectoryBox, Center());
    overlays.Add(m_bonesBox, Center());
#ifndef __ANDROID__
    overlays.Add(Dim("Dashed: history  |  Solid: future  |  Diamond: now"), Center());
#endif
    col.Add(overlays);
#ifdef __ANDROID__
    col.Add(Dim("Past: dashed   ·   Future: solid   ·   Now: diamond"));
#endif
    auto transport=ae::HBox(6.0);transport.Padding(6.0);
    const auto weak=weak_from_this();
    m_play=ae::ToolButton("pause","Play or pause animation preview");
    m_play.OnClick(Guard(weak,[](PoseSearchEditor& self){self.m_playing=!self.m_playing;}));
    transport.Add(m_play,Center());
    m_scrubber=ae::Slider(0.0,1.0,0.0);
    m_scrubber.OnChanged(Guard(weak,[](PoseSearchEditor& self,const ae::Event& e){self.m_seeking=true;self.m_time=e.value*(self.m_previewClip?self.m_previewClip->Duration():0.0);self.TickPreview();}));
    m_scrubber.OnCommit(Guard(weak,[](PoseSearchEditor& self,const ae::Event&){self.m_seeking=false;}));
    transport.Add(m_scrubber,ae::Slot::Aligned(AE_ALIGN_FILL,AE_ALIGN_CENTER).Stretch(1.0F));
    m_clock=Dim("0.00 / 0.00 s");transport.Add(m_clock,Center());
    col.Add(transport);
    return col;
}

ae::Widget PoseSearchEditor::BuildTagInspector() {
#ifdef __ANDROID__
    // Keep Find and the tag filter above the fold on short landscape screens.
    auto root=ae::SplitH();
#else
    auto root=ae::SplitV();
#endif
    auto tags=ae::VBox(6.0);tags.Padding(8.0);
    tags.Add(Heading("Tag Inspector"));
#ifdef __ANDROID__
    tags.Add(Dim("Read only"));
    tags.Add(Dim("Edit in Pose Database → Clips"));
#else
    tags.Add(Dim("Read only · Edit tags in Pose Database → Clips."));
#endif
    m_tags=ae::VBox(4.0);
    tags.Add(ae::Scroll().Add(m_tags),ae::Slot::Fill());
#ifdef __ANDROID__
    root.Add(tags,ae::Slot::Pane(216.0F,172.0F));
#else
    root.Add(tags,ae::Slot::Pane(0.0F,180.0F).Stretch(1.0F));
#endif
    auto search=ae::VBox(5.0);search.Padding(8.0);
    auto header=ae::HBox(5.0);header.Add(Heading("Similar Poses"),ae::Slot::Aligned(AE_ALIGN_FILL,AE_ALIGN_CENTER).Stretch(1.0F));
    auto find=ae::ToolButton("search","Find nearest poses in the built database","Find");
    const auto weak=weak_from_this();find.OnClick(Guard(weak,[](PoseSearchEditor& self){self.FindSimilar();}));header.Add(find,Center());search.Add(header);
    std::vector<std::string> filters{"All tags"};for(const auto& tag:m_document.Schema().tags)filters.push_back(tag);
    m_tagFilter=ae::Combo(filters,0);
    m_tagFilter.OnChanged(Guard(weak,[filters](PoseSearchEditor& self,const ae::Event& event){
        const int row=std::clamp(event.row,0,static_cast<int>(filters.size())-1);
        self.m_filterTag=row==0?std::string{}:filters[static_cast<std::size_t>(row)];
        if (self.m_previewGuid != 0U) self.FindSimilar();
    }));
    search.Add(Row("Require tag",m_tagFilter));
    m_searchSummary=Dim("Pause on a pose, then Find to search the built database.");
    search.Add(m_searchSummary);
    m_matchTable.Columns({{"rank","#",28.0F,24.0F,AE_ALIGN_START},{"clip","Animation",130.0F,70.0F,AE_ALIGN_START},
                          {"time","Time",62.0F,48.0F,AE_ALIGN_START},{"variant","Variant",76.0F,54.0F,AE_ALIGN_START},
                          {"cost","Cost",72.0F,48.0F,AE_ALIGN_START}});
    m_matchTable.Cells(CellTextGuard(weak,[](PoseSearchEditor& self,int row,int col)->std::string{
        if(row<0||row>=static_cast<int>(self.m_matches.size()))return{};
        const auto& match=self.m_matches[static_cast<std::size_t>(row)];
        if(col==0)return std::to_string(row+1);if(col==1)return match.clipName;if(col==2)return TimeText(match.time);
        if(col==3)return match.mirrored?"Mirrored":"Original";
        char b[32];std::snprintf(b,sizeof(b),"%.4f",match.cost);return b;
    }));
    m_matchTable.OnActivate(Guard(weak,[](PoseSearchEditor& self,const ae::Event& event){self.PreviewMatch(event.row);}));
    search.Add(m_matchTable,ae::Slot::Fill());
#ifdef __ANDROID__
    root.Add(search,ae::Slot::Pane(0.0F,225.0F).Stretch(1.0F));
#else
    root.Add(search,ae::Slot::Pane(230.0F,180.0F));
#endif
    return root;
}

namespace {
std::string LiveSourceName(const LivePoseTraceSource& source) {
    const auto owner = source.owner;
    return "Entity " + std::to_string(owner.index) + ":" + std::to_string(owner.generation) +
           " · Node " + std::to_string(owner.nodeId) + " · Stream " + std::to_string(source.token);
}

std::string TraceCost(float value) {
    if (value < 0.0F || !std::isfinite(value)) return "—";
    char cost[32];
    std::snprintf(cost, sizeof(cost), "%.5g", static_cast<double>(value));
    return cost;
}

std::string TraceDelta(const std::optional<float> difference) {
    if (!difference) return "—";
    if (*difference == 0.0F) return "0";
    char out[32];
    std::snprintf(out, sizeof(out), "%+.4g", static_cast<double>(*difference));
    return out;
}

std::string TraceClipName(const PoseSearchTraceRow& row) {
    if (row.row < 0) return "—";
    if (row.clipId.empty()) return row.clip ? std::to_string(row.clip) : "—";
    return ParseBuiltClipId(row.clipId) ? row.clipId.substr(0U, row.clipId.rfind('@')) : row.clipId;
}

const PoseSearchTraceRow& ReplayScoreRow(const PoseSearchTraceFrame& frame, const int row) {
    return row == 0 ? frame.selected : row == 1 ? frame.continuing : frame.candidate;
}

std::optional<float> ReplayScoreCost(const PoseSearchTraceFrame& frame, const int row) {
    if (ReplayScoreRow(frame, row).row < 0) return std::nullopt;
    if (row == 0) return SelectedReplayCost(frame);
    return CapturedReplayCost(row == 1 ? frame.continuingCost : frame.candidateCost);
}

std::string TraceName(const std::string& name) {
    return name.empty() ? "—" : name;
}
} // namespace

ae::Widget PoseSearchEditor::BuildLiveTrace() {
    const auto weak = weak_from_this();
    auto workspace = ae::VBox();
#ifdef __ANDROID__
    auto panel = ae::VBox(4.0);
    panel.Padding(6.0);
#else
    auto panel = ae::VBox(7.0);
    panel.Padding(12.0);
#endif
    m_liveTraceWorkspace = panel;
    workspace.Add(panel, ae::Slot::Fill());
#ifndef __ANDROID__
    panel.Add(Heading("Live Pose Search Trace"));
#endif

    auto controls = ae::HBox(8.0);
    m_traceSelector = ae::Combo({"Choose a live source"},0);
    m_traceSelector.OnChanged(Guard(weak,[](PoseSearchEditor& self,const ae::Event& event){
        const auto index = static_cast<std::size_t>(std::max(event.row,0));
        const auto token = index > 0 && index <= self.m_traceSources.size()
                               ? self.m_traceSources[index - 1U].token : 0U;
        if (token != self.m_traceSource) {
            self.StopLiveTrace();
            self.m_traceSource = token;
            self.m_traceStartRejected = false;
            self.RefreshLiveTrace();
        }
    }));
    m_traceSelector.Tooltip("Play a scene with an active Pose Search node. Database preview is not a live source.");
    controls.Add(m_traceSelector,ae::Slot::Fill().Stretch(1.0F));
    m_traceToggle = ae::Button("Start capture","play");
    m_traceToggle.Tooltip("Record this node's decisions and, on supported rigs, its poses for Full Replay.");
    m_traceToggle.OnClick(Guard(weak, [](PoseSearchEditor& self) { self.RequestTraceCapture(); }));
    controls.Add(m_traceToggle,Center());
    panel.Add(controls);

    m_traceStatus = Dim("");
    m_traceSourceLabel = Dim("");
    panel.Add(m_traceStatus);
    panel.Add(m_traceSourceLabel);
    m_traceReplayHint = Dim("Pose replay unavailable for this rig. Decisions can still be inspected.");
    panel.Add(m_traceReplayHint);
    auto guide = ae::VBox(5.0);
    guide.Padding(10.0);
    guide.Add(Heading("Record a gameplay decision"));
    guide.Add(Dim("1. Press Play in the Level Editor."));
    guide.Add(Dim("2. Choose a running Pose Search node and start capture."));
    guide.Add(Dim("3. Stop capture to scrub its decision history."));
    if (m_replayView.SupportsReplay()) {
        guide.Add(Dim("Full Replay opens once a pose has been recorded."));
    }
    m_traceGuide = ae::Panel().Add(guide);
#ifdef __ANDROID__
    auto guideScroll = ae::Scroll().Add(m_traceGuide);
    panel.Add(guideScroll, ae::Slot::Fill());
    m_traceGuideScroll = guideScroll;
#else
    panel.Add(m_traceGuide);
#endif
    auto timeline = ae::HBox(6.0);
    m_traceBack = ae::Button("Previous");
    m_traceForward = ae::Button("Next");
    m_traceLatest = ae::Button("Follow latest");
    m_traceBack.OnClick(Guard(weak,[](PoseSearchEditor& self){
        if (self.m_traceView.displayed > self.m_traceView.oldest) {
            self.m_traceOrdinal = self.m_traceView.displayed - 1U;
            self.RefreshLiveTrace();
        }
    }));
    m_traceForward.OnClick(Guard(weak,[](PoseSearchEditor& self){
        if (self.m_traceView.displayed < self.m_traceView.newest) {
            self.m_traceOrdinal = self.m_traceView.displayed + 1U;
            self.RefreshLiveTrace();
        }
    }));
    m_traceLatest.OnClick(Guard(weak,[](PoseSearchEditor& self){
        self.m_traceOrdinal = 0U;
        self.RefreshLiveTrace();
    }));
    timeline.Add(m_traceBack,Center());
    timeline.Add(m_traceForward,Center());
    timeline.Add(m_traceLatest,Center());
    m_traceSequence = Dim("");
    m_traceNavigation = timeline;
#ifndef __ANDROID__
    panel.Add(timeline);
#endif
    auto actions = ae::HBox(6.0);
    if (m_tracePathView.SupportsLines()) {
        m_tracePathToggle = ae::Button("Compare paths");
        m_tracePathToggle.OnClick(Guard(weak, [](PoseSearchEditor& self) {
            if (self.m_replayVisible) self.ShowReplayPanel(false);
            self.m_traceShowPaths = !self.m_traceShowPaths;
            self.UpdateTraceReviewLayout(self.m_traceView.frame.has_value(), !self.m_replayDecisions.empty());
            self.m_tracePathToggle.Text(self.m_traceShowPaths ? "Show costs" : "Compare paths");
            self.RefreshTracePaths(self.m_traceShowPaths);
        }));
        actions.Add(m_tracePathToggle, Center());
    }
    if (m_replayView.SupportsReplay()) {
        m_replayToggle = ae::Button("Full Replay");
        m_replayToggle.OnClick(Guard(weak, [](PoseSearchEditor& self) {
            self.ShowReplayPanel(!self.m_replayVisible);
        }));
        actions.Add(m_replayToggle, Center());
    }
    m_traceReviewActions = actions;
#ifdef __ANDROID__
    // Keep capture and review actions above the independently scrollable pages.
    auto reviewBar = ae::HBox(8.0);
    reviewBar.Add(timeline, Center());
    reviewBar.Add(actions, Center());
    panel.Add(reviewBar);
    m_traceReviewBar = reviewBar;
#else
    panel.Add(actions);
#endif
    auto readouts = ae::VBox(3.0);
    m_traceReadouts = readouts;
    readouts.Add(m_traceSequence);
    m_traceDecision = Heading("");
    m_traceRoute = Dim("");
    m_traceDatabase = Dim("");
    m_tracePlaying = Dim("");
    readouts.Add(m_traceDecision);
    readouts.Add(m_traceRoute);
    readouts.Add(m_traceDatabase);
    readouts.Add(m_tracePlaying);
#ifndef __ANDROID__
    panel.Add(readouts);
#endif
    m_traceRows.Columns({{"kind","Decision row",145.0F,100.0F,AE_ALIGN_START},
                         {"name","Animation",195.0F,110.0F,AE_ALIGN_START},
                         {"row","Row",66.0F,52.0F,AE_ALIGN_START},
                         {"time","Time",84.0F,65.0F,AE_ALIGN_START},
                         {"cost","Total cost",100.0F,75.0F,AE_ALIGN_START}});
    m_traceRows.Cells(CellTextGuard(weak,[](PoseSearchEditor& self,int row,int col)->std::string{
        if (!self.m_traceView.frame || row < 0 || row > 2) return {};
        const auto& frame = *self.m_traceView.frame;
        const auto& pose = row == 0 ? frame.continuing : row == 1 ? frame.candidate : frame.selected;
        if (col == 0) return row == 0 ? "Continuing" : row == 1 ? "Candidate" : "Selected";
        if (pose.row < 0) return "—";
        if (col == 1) {
            if (pose.clipId.empty()) return std::to_string(pose.clip);
            return ParseBuiltClipId(pose.clipId) ? pose.clipId.substr(0U,pose.clipId.rfind('@')) : pose.clipId;
        }
        if (col == 2) return std::to_string(pose.row);
        if (col == 3) return TimeText(pose.timeSeconds);
        return row == 2 ? "—" : TraceCost(row == 0 ? frame.continuingCost : frame.candidateCost);
    }));
#ifndef __ANDROID__
    panel.Add(m_traceRows,ae::Slot::Fill().Stretch(1.0F));
    m_traceCostsHeading = Heading("Squared cost by schema channel");
    panel.Add(m_traceCostsHeading);
#endif
    m_traceChannels.Columns({{"channel","Channel",230.0F,125.0F,AE_ALIGN_START},
                             {"continuing","Continuing",110.0F,80.0F,AE_ALIGN_START},
                             {"candidate","Candidate",110.0F,80.0F,AE_ALIGN_START}});
    m_traceChannels.Cells(CellTextGuard(weak,[](PoseSearchEditor& self,int row,int col)->std::string{
        if (!self.m_traceView.frame || row < 0 || static_cast<std::size_t>(row) >= self.m_traceView.frame->channelCosts.size()) return {};
        const auto& cost = self.m_traceView.frame->channelCosts[static_cast<std::size_t>(row)];
        if (col == 0) return cost.channelId;
        return TraceCost(col == 1 ? cost.continuing : cost.candidate);
    }));
#ifdef __ANDROID__
    auto stats = ae::VBox(4.0);
    auto statsTabs = ae::Segmented({"Summary", "Poses", "Costs"}, 0);
    statsTabs.MinHeight(34.0);
    stats.Add(statsTabs);
    auto statsPages = ae::Stack();
    auto summary = ae::VBox();
    summary.Add(readouts, ae::Slot::Aligned(AE_ALIGN_FILL, AE_ALIGN_START).Margin(0.0F, 0.0F, 22.0F, 0.0F));
    statsPages.Add(ae::Scroll().Add(summary));
    statsPages.Add(m_traceRows);
    statsPages.Add(m_traceChannels);
    statsTabs.OnChanged(Guard(weak, [statsPages](PoseSearchEditor&, const ae::Event& event) {
        auto pages = statsPages;
        pages.Selected(event.row);
    }));
    stats.Add(statsPages, ae::Slot::Fill());
    panel.Add(stats, ae::Slot::Fill());
    m_traceStats = stats;
#else
    panel.Add(m_traceChannels,ae::Slot::Fill().Stretch(2.0F));
#endif
    if (m_tracePathView.SupportsLines()) {
        m_tracePathPanel = ae::VBox(6.0);
        auto header = ae::HBox(8.0);
        m_tracePathLegend = Dim("");
        header.Add(m_tracePathLegend, ae::Slot::Fill().Stretch(1.0F));
        auto frame = ae::Button("Frame paths");
        frame.OnClick(Guard(weak, [](PoseSearchEditor& self) { self.RefreshTracePaths(true); }));
        header.Add(frame, Center());
        m_tracePathPanel.Add(header);
        m_tracePathPanel.Add(Dim("Same recorded decision and origin. Drag to orbit; pinch or scroll to zoom."));
        m_tracePathPanel.Add(m_tracePathView.GetWidget(), ae::Slot::Fill());
        m_tracePathPanel.Visible(false);
        panel.Add(m_tracePathPanel, ae::Slot::Fill().Stretch(3.0F));
    }
    if (m_replayView.SupportsReplay()) {
        m_replayPanel = ae::VBox(3.0);
        m_replayPanel.Padding(6.0);
        auto bar = ae::HBox(6.0);
        bar.Padding(4.0);
        auto backToTrace = ae::ToolButton("", "Return to capture and live decision details", "Live Trace");
        backToTrace.OnClick(Guard(weak, [](PoseSearchEditor& self) { self.ShowReplayPanel(false); }));
        bar.Add(backToTrace, Center());
        bar.Add(ae::Separator(), ae::Slot::Pad(2.0F));
        bar.Add(Heading("Full Replay"), Center());
        m_replayStop = ae::ToolButton("pause", "Freeze the live recording", "Stop capture");
        m_replayStop.OnClick(Guard(weak, [](PoseSearchEditor& self) {
            self.StopLiveTrace();
            self.RefreshLiveTrace();
        }));
        m_replayStop.Visible(false);
        bar.Add(m_replayStop, Center());
        bar.Add(ae::HBox(), ae::Slot::Fill());
        if (m_replayView.SupportsReplayTrajectories()) {
            m_replayTrajectories = ae::CheckBox("Trajectories", true);
            m_replayTrajectories.Tooltip("Cyan: predicted. Amber: recorded travel.");
            m_replayTrajectories.OnChanged(Guard(weak, [](PoseSearchEditor& self, const ae::Event&) {
                self.RefreshLiveTrace();
            }));
            bar.Add(m_replayTrajectories, Center());
        }
#ifndef __ANDROID__
        m_replayDetailsToggle = ae::CheckBox("Details", true);
        m_replayDetailsToggle.OnChanged(Guard(weak, [](PoseSearchEditor& self, const ae::Event&) {
            self.m_replayDetails.Visible(self.m_replayDetailsToggle.IsChecked());
        }));
        bar.Add(m_replayDetailsToggle, Center());
        auto body = ae::SplitH();
#endif
        m_replayPanel.Add(ae::Panel().Add(bar));

        auto viewport = ae::Panel();
        auto view = m_replayView.GetWidget();
        view.Visible(false);
        viewport.Add(view, ae::Slot::Fill());
#ifndef __ANDROID__
        body.Add(viewport, ae::Slot::Pane(0.0F, 245.0F).Stretch(1.0F));
#endif
        auto details = ae::VBox(5.0);
        details.Padding(9.0);
        details.Add(Heading("Capture"));
        m_replaySource = Dim("No capture");
        m_replayStatus = Dim("Start a capture from Live Trace.");
        m_replayPoseTrack = Dim("");
        details.Add(m_replaySource);
        details.Add(m_replayStatus);
        details.Add(m_replayPoseTrack);
        details.Add(ae::Separator());
        details.Add(Heading("Pose Search"));
        m_replayDecisionTrack = Dim("");
        m_replayMatchedClip = Dim("");
        m_replayContinuingClip = Dim("");
        m_replaySearchStats = Dim("");
        details.Add(m_replayDecisionTrack);
        details.Add(m_replayMatchedClip);
        details.Add(m_replayContinuingClip);
        details.Add(m_replaySearchStats);
        if (ae::Timeline::SupportsHierarchy()) {
            m_replayTrackName = Heading("");
            m_replayTrackReadout = Dim("");
            m_replayTrackName.Visible(false);
            m_replayTrackReadout.Visible(false);
            details.Add(m_replayTrackName);
            details.Add(m_replayTrackReadout);
        }
        if (m_replayView.SupportsReplayTrajectories()) {
            details.Add(ae::Separator());
            details.Add(Heading("Trajectories"));
            details.Add(Dim("Cyan · Predicted query"));
            details.Add(Dim("Amber · Actual recorded travel"));
        }
        details.Add(ae::Separator());
        details.Add(Dim("Drag to orbit · Scroll or pinch to zoom"));
        m_replayDetails = ae::Panel().Add(BuildReplayInspector(details));
#ifndef __ANDROID__
        body.Add(m_replayDetails, ae::Slot::Pane(294.0F, 220.0F));
#endif

        auto transport = ae::HBox(5.0);
        transport.Padding(4.0);
        m_replayBack = ae::ToolButton("", "Previous recorded frame", "Prev");
        m_replayBack.OnClick(Guard(weak, [](PoseSearchEditor& self) {
            self.m_replayPlaying = false;
            if (self.m_replayInfo.displayed > self.m_replayInfo.oldest) {
                self.m_replayOrdinal = self.m_replayInfo.displayed - 1U;
                self.RefreshLiveTrace();
            }
        }));
        m_replayNext = ae::ToolButton("", "Next recorded frame", "Next");
        m_replayNext.OnClick(Guard(weak, [](PoseSearchEditor& self) {
            self.m_replayPlaying = false;
            if (self.m_replayInfo.displayed < self.m_replayInfo.newest) {
                self.m_replayOrdinal = self.m_replayInfo.displayed + 1U;
                self.RefreshLiveTrace();
            }
        }));
        m_replayFollow = ae::ToolButton("", "Jump to latest recorded frame", "Latest");
        m_replayFollow.OnClick(Guard(weak, [](PoseSearchEditor& self) {
            self.m_replayPlaying = false;
            self.m_replayOrdinal = 0U;
            self.RefreshLiveTrace();
        }));
        m_replayPlay = ae::Button("Play", "play").Style(1);
        m_replayPlay.OnClick(Guard(weak, [](PoseSearchEditor& self) {
            if (!self.m_replayPlaying) {
                if (self.m_replayInfo.recording || self.m_replayInfo.oldest >= self.m_replayInfo.newest) return;
                if (self.m_replayInfo.displayed >= self.m_replayInfo.newest) {
                    self.m_replayOrdinal = self.m_replayInfo.oldest;
                    self.RefreshReplay();
                }
                self.m_replayPlaybackStart = self.m_replayInfo.seconds;
                self.m_replayPlaybackClock = std::chrono::steady_clock::now();
            }
            self.m_replayPlaying = !self.m_replayPlaying;
            self.RefreshLiveTrace();
        }));
        transport.Add(m_replayPlay,Center());
        m_replaySlider = ae::Slider(0.0, 1.0, 1.0);
        m_replaySlider.OnChanged(Guard(weak, [](PoseSearchEditor& self, const ae::Event& event) {
            if (self.m_replaySettingSlider || self.m_replayInfo.oldest == 0U) return;
            self.m_replayPlaying = false;
            const auto span = self.m_replayInfo.newest - self.m_replayInfo.oldest;
            self.m_replayOrdinal = self.m_replayInfo.oldest +
                static_cast<std::uint64_t>(std::llround(std::clamp(event.value, 0.0F, 1.0F) * span));
            self.RefreshLiveTrace();
        }));
        m_replayClock = Dim("No frames");
        transport.Add(m_replayBack,Center());
        transport.Add(m_replayNext,Center());
        transport.Add(m_replayFollow,Center());
#ifdef __ANDROID__
        // Quick scrubbing stays reachable even when reading scores or viewing the pose.
        transport.Add(m_replaySlider, ae::Slot::Aligned(AE_ALIGN_FILL, AE_ALIGN_CENTER).Stretch(1.0F));
#else
        transport.Add(ae::HBox(), ae::Slot::Fill());
#endif
        transport.Add(m_replayClock,Center());
#ifndef __ANDROID__
        auto sequence = ae::VBox(3.0);
        sequence.Add(transport);
#endif
        if (m_replayTimeline) {
            m_replayTimeline.OnChanged(Guard(weak, [](PoseSearchEditor& self, const ae::Event& event) {
                self.SeekReplayTimeline(event.value);
            }));
            if (ae::Timeline::SupportsHierarchy()) {
                m_replayTimeline.On(AE_EVENT_SELECT, Guard(weak, [](PoseSearchEditor& self, const ae::Event& event) {
                    self.m_selectedReplayTrack = event.text;
                    self.ShowReplayInspectorPage(event.text == "search" ? 1 : 0);
                    self.RefreshLiveTrace();
                }));
            }
            m_replayTimeline.Tooltip("Expand groups on the left. Drag across time to scrub; gold markers are Pose Search switches.");
            ClearReplayTimeline(m_replayTimeline);
#ifndef __ANDROID__
            sequence.Add(m_replayTimeline);
#endif
        }
#ifdef __ANDROID__
        // On a shallow landscape display a viewport/timeline split leaves both too
        // short. The expandable hierarchy gets its own page, not a clipped dock.
        auto replayTabs = ae::Segmented(m_replayTimeline
            ? std::vector<std::string>{"Viewport", "Timeline", "Details"}
            : std::vector<std::string>{"Viewport", "Details"}, 0);
        replayTabs.MinHeight(34.0);
        auto replayPages = ae::Stack();
        replayPages.Add(viewport);
        if (m_replayTimeline) {
            auto timelineBody = ae::VBox();
            timelineBody.Add(m_replayTimeline,
                ae::Slot::Aligned(AE_ALIGN_FILL, AE_ALIGN_START).Margin(0.0F, 0.0F, 22.0F, 0.0F));
            replayPages.Add(ae::Scroll().Add(timelineBody));
        }
        replayPages.Add(m_replayDetails);
        replayTabs.OnChanged(Guard(weak, [replayPages](PoseSearchEditor& self, const ae::Event& event) {
            auto pages = replayPages;
            pages.Selected(event.row);
            self.m_replayPage = event.row;
            self.RefreshWorkspaceViewVisibility();
        }));
        m_replayPanel.Add(replayTabs);
        m_replayPanel.Add(replayPages, ae::Slot::Fill());
        m_replayPanel.Add(transport);
#else
        else {
            sequence.Add(m_replaySlider);
        }
        auto dock = ae::SplitV();
        dock.Add(body, ae::Slot::Pane(0.0F, 176.0F).Stretch(1.0F));
        auto sequenceScroll = ae::Scroll().Add(sequence);
        auto sequencePanel = ae::Panel().Add(sequenceScroll);
        const bool tree = ae::Timeline::SupportsHierarchy();
        dock.Add(sequencePanel, ae::Slot::Pane(tree ? 164.0F : m_replayTimeline ? 138.0F : 70.0F,
                                              m_replayTimeline ? 122.0F : 64.0F));
        m_replayPanel.Add(dock, ae::Slot::Fill());
#endif
        m_replayPanel.Visible(false);
        workspace.Add(m_replayPanel, ae::Slot::Fill());
    }
    return workspace;
}

ae::Widget PoseSearchEditor::BuildReplayInspector(const ae::Widget& overview) {
    const auto weak = weak_from_this();
    auto inspector = ae::VBox(3.0);
    auto header = ae::VBox(4.0);
    header.Padding(6.0);
    m_inspectorTabs = ae::Segmented({"Overview", "Scores", "Channels"}, 0);
    m_inspectorTabs.OnChanged(Guard(weak, [](PoseSearchEditor& self, const ae::Event& event) {
        self.ShowReplayInspectorPage(event.row);
    }));
    header.Add(m_inspectorTabs);
    inspector.Add(header);
    m_inspectorPages = ae::Stack();
    auto overviewContent = overview;
#ifdef __ANDROID__
    m_inspectorPages.Add(ae::Scroll().Add(overviewContent));
#else
    m_inspectorPages.Add(ae::Scroll().Add(overviewContent.FixedWidth(184.0)));
#endif

    auto score = ae::VBox(6.0);
    score.Padding(8.0);
    score.Add(Heading("Recorded decision"));
    m_inspectorScoreFrame = Dim("No decision recorded for this frame");
    m_inspectorScoreSummary = Dim("");
    score.Add(m_inspectorScoreFrame);
    score.Add(m_inspectorScoreSummary);
    m_inspectorScores.Columns({{"role", "Role", 76.0F, 55.0F, AE_ALIGN_START},
                               {"clip", "Animation", 134.0F, 64.0F, AE_ALIGN_START},
                               {"cost", "Cost", 55.0F, 45.0F, AE_ALIGN_CENTER}});
    m_inspectorScores.Sortable(false).FixedHeight(118.0F);
    m_inspectorScores.Cells(CellTextGuard(weak, [](PoseSearchEditor& self, int row, int column) -> std::string {
        if (!self.m_traceView.frame || row < 0 || row > 2) return {};
        const auto& frame = *self.m_traceView.frame;
        const auto& pose = ReplayScoreRow(frame, row);
        if (column == 0) return row == 0 ? "Selected" : row == 1 ? "Current" : "Best";
        if (column == 1) return TraceClipName(pose);
        return ReplayScoreText(ReplayScoreCost(frame, row), true);
    }));
    m_inspectorScores.OnSelect(Guard(weak, [](PoseSearchEditor& self) { self.RefreshReplayInspector(); }));
    score.Add(m_inspectorScores);
    m_inspectorScoreRow = Dim("Select a row for clip sample and cost.");
    score.Add(m_inspectorScoreRow);
    m_inspectorScoreValue = Dim("");
    score.Add(m_inspectorScoreValue);
    score.Add(ae::Separator());
    score.Add(Dim("Lower cost is better."));
    score.Add(Dim("Only the best candidate is retained."));
#ifdef __ANDROID__
    m_inspectorPages.Add(ae::Scroll().Add(score));
#else
    m_inspectorPages.Add(ae::Scroll().Add(score.FixedWidth(194.0)));
#endif

    auto channels = ae::VBox(6.0);
    channels.Padding(8.0);
    channels.Add(Heading("Cost by channel"));
    m_inspectorChannelFrame = Dim("No channel costs at this frame");
    channels.Add(m_inspectorChannelFrame);
    m_inspectorChannels.Columns({{"channel", "Channel", 98.0F, 66.0F, AE_ALIGN_START},
                                 {"current", "Now", 51.0F, 43.0F, AE_ALIGN_CENTER},
                                 {"best", "Best", 51.0F, 43.0F, AE_ALIGN_CENTER},
                                 {"delta", "Delta", 58.0F, 48.0F, AE_ALIGN_CENTER}});
    m_inspectorChannels.Sortable(false);
    m_inspectorChannels.Cells(CellTextGuard(weak, [](PoseSearchEditor& self, int row, int column) -> std::string {
        if (!self.m_traceView.frame || row < 0 || static_cast<std::size_t>(row) >= self.m_traceView.frame->channelCosts.size()) {
            return {};
        }
        const auto& cost = self.m_traceView.frame->channelCosts[static_cast<std::size_t>(row)];
        if (column == 0) return cost.channelId;
        if (column == 1) return CompactReplayNumber(CapturedReplayCost(cost.continuing));
        if (column == 2) return CompactReplayNumber(CapturedReplayCost(cost.candidate));
        return CompactReplayNumber(ReplayCostDelta(cost.candidate, cost.continuing), true);
    }));
    m_inspectorChannels.OnSelect(Guard(weak, [](PoseSearchEditor& self) { self.RefreshReplayInspector(); }));
    channels.Add(m_inspectorChannels, ae::Slot::Fill());
    m_inspectorChannelName = Heading("");
    m_inspectorChannelValues = Dim("");
    channels.Add(m_inspectorChannelName);
    channels.Add(m_inspectorChannelValues);
    m_inspectorChannelGap = Dim("");
    channels.Add(m_inspectorChannelGap);
    channels.Add(Dim("Negative delta favors Best over Now."));
    m_inspectorPages.Add(channels);
    inspector.Add(m_inspectorPages, ae::Slot::Fill());
    return inspector;
}

void PoseSearchEditor::ShowReplayInspectorPage(const int page) {
    if (page < 0 || page > 2 || m_replayInspectorPage == page) return;
    m_replayInspectorPage = page;
    m_inspectorTabs.Selected(page);
    m_inspectorPages.Selected(page);
}

void PoseSearchEditor::RefreshReplayInspector(const bool refreshTables) {
    if (!m_replayVisible || !m_inspectorPages) return;
    const auto& frame = m_traceView.frame;
    const std::string stamp = "Frame " + std::to_string(m_replayInfo.renderedFrame) +
        " · " + TimeText(m_replayInfo.seconds);
    m_inspectorScoreFrame.Text(frame ? stamp : "No decision recorded for this frame");
    m_inspectorScoreSummary.Text(frame ? std::string(PoseSearchReasonName(frame->reason)) +
        (frame->fromCache ? " · Cached result" : frame->searched ? " · Searched" : " · No search") : "");
    const auto selection = m_inspectorScores.Selection();
    std::string clipSample = frame ? "Select a row for clip sample and cost." : "";
    std::string scoreValue;
    if (frame && !selection.empty() && selection.front() >= 0 && selection.front() <= 2) {
        const auto& pose = ReplayScoreRow(*frame, selection.front());
        clipSample = pose.row < 0 ? "This pose was not recorded." :
            "DB row " + std::to_string(pose.row) + " · " + TimeText(pose.timeSeconds) + " in clip";
        const auto cost = ReplayScoreCost(*frame, selection.front());
        if (pose.row >= 0) scoreValue = cost ? "Recorded cost: " + ReplayScoreText(cost) : "Cost not recorded.";
    }
    m_inspectorScoreRow.Text(clipSample).Tooltip(clipSample);
    m_inspectorScoreValue.Text(scoreValue).Tooltip(scoreValue).Visible(!scoreValue.empty());
    const bool hasChannels = frame && !frame->channelCosts.empty();
    m_inspectorChannelFrame.Text(hasChannels ? stamp : "No channel costs at this frame");
    const auto gap = frame ? LargestReplayChannelGap(*frame) : std::nullopt;
    const std::string gapText = gap
        ? "Largest gap: " + frame->channelCosts[gap->channelIndex].channelId + " " + TraceDelta(gap->delta) : "";
    m_inspectorChannelGap.Text(gapText).Tooltip(gapText).Visible(!gapText.empty());
    const auto channelSelection = m_inspectorChannels.Selection();
    const PoseSearchTraceChannelCost* picked = nullptr;
    if (hasChannels && !channelSelection.empty() && channelSelection.front() >= 0 &&
        static_cast<std::size_t>(channelSelection.front()) < frame->channelCosts.size()) {
        picked = &frame->channelCosts[static_cast<std::size_t>(channelSelection.front())];
    }
    const std::string channelName = picked ? picked->channelId : "";
    const std::string channelValues = picked ? "Now " + TraceCost(picked->continuing) + " · Best " +
        TraceCost(picked->candidate) + " · Delta " + TraceDelta(ReplayCostDelta(picked->candidate, picked->continuing))
        : hasChannels ? "Select a channel for precise values." : "";
    m_inspectorChannelName.Text(channelName).Tooltip(channelName).Visible(!channelName.empty());
    m_inspectorChannelValues.Text(channelValues).Tooltip(channelValues).Visible(!channelValues.empty());
    if (refreshTables) {
        m_inspectorScores.Rows(frame ? 3 : 0).Refresh();
        m_inspectorChannels.Rows(hasChannels ? static_cast<int>(frame->channelCosts.size()) : 0).Refresh();
    }
}

void PoseSearchEditor::RememberReplayDecision(const std::uint64_t ordinal, const double seconds) {
    auto decision = m_traceCapture ? m_traceCapture->Read(0U).frame : std::optional<PoseSearchTraceFrame>{};
    std::shared_ptr<const PoseSearchTraceFrame> snapshot;
    if (decision) {
        if (!m_replayDecisions.empty() && m_replayDecisions.back().decision &&
            m_replayDecisions.back().decision->inputFrame == decision->inputFrame) {
            snapshot = m_replayDecisions.back().decision;
        } else {
            snapshot = std::make_shared<const PoseSearchTraceFrame>(std::move(*decision));
        }
    }
    m_replayDecisions.push_back({ordinal, seconds, std::move(snapshot)});
    if (m_replayDecisions.size() > 1440U) m_replayDecisions.pop_front();
}

void PoseSearchEditor::ShowReplayPanel(const bool show) {
    m_replayVisible = show;
    m_replayInspectorDirty = true;
    if (!show) m_replayPlaying = false;
    m_liveTraceWorkspace.Visible(!show);
    m_replayPanel.Visible(show);
    if (show) {
        m_traceShowPaths = false;
        m_tracePathPanel.Visible(false);
        m_tracePathToggle.Text("Compare paths");
    }
    m_traceReviewLayout.reset();
    RefreshWorkspaceViewVisibility();
    RefreshLiveTrace();
}

void PoseSearchEditor::RefreshReplay() {
    if (!m_replayView.SupportsReplay() || !m_replayVisible) return;
    if (m_replayPlaying && !m_replayDecisions.empty()) {
        const double elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() -
                                                              m_replayPlaybackClock).count();
        const auto at = std::upper_bound(m_replayDecisions.begin(), m_replayDecisions.end(),
            m_replayPlaybackStart + elapsed,
            [](const double time, const ReplayDecision& sample) { return time < sample.seconds; });
        if (at != m_replayDecisions.begin()) m_replayOrdinal = std::prev(at)->ordinal;
        if (at == m_replayDecisions.end()) m_replayPlaying = false;
    }
    m_replayInfo = m_replayView.ShowReplay(m_replayOrdinal);
    if (m_replayOrdinal != 0U) m_replayOrdinal = m_replayInfo.displayed;
    while (!m_replayDecisions.empty() && m_replayDecisions.front().ordinal < m_replayInfo.oldest) {
        m_replayDecisions.pop_front();
    }
    const bool hasFrames = m_replayInfo.oldest != 0U;
    m_replayBack.Enabled(hasFrames && m_replayInfo.displayed > m_replayInfo.oldest);
    m_replayNext.Enabled(hasFrames && m_replayInfo.displayed < m_replayInfo.newest);
    m_replayFollow.Enabled(hasFrames && m_replayOrdinal != 0U);
    m_replayPlay.Enabled(hasFrames && !m_replayInfo.recording && m_replayInfo.oldest < m_replayInfo.newest)
                .Text(m_replayPlaying ? "Pause" : "Play").Icon(m_replayPlaying ? "pause" : "play");
    RefreshReplayTimeline();
    m_replaySlider.Enabled(hasFrames && m_replayInfo.oldest < m_replayInfo.newest);
    m_replaySettingSlider = true;
    m_replaySlider.Value(m_replayInfo.newest > m_replayInfo.oldest ?
        static_cast<double>(m_replayInfo.displayed - m_replayInfo.oldest) /
        static_cast<double>(m_replayInfo.newest - m_replayInfo.oldest) : 1.0);
    m_replaySettingSlider = false;
    m_replayClock.Text(hasFrames ? "Frame " + std::to_string(m_replayInfo.renderedFrame) +
                                      "  |  " + TimeText(m_replayInfo.seconds) : "No frames");
    m_replaySource.Text(m_recordedSource ? LiveSourceName(*m_recordedSource) : "No capture");
    m_replayStatus.Text(m_replayUnavailable ? "Replay needs one supported rig."
        : hasFrames ? (m_replayInfo.recording ? "Recording" : "Frozen recording")
                    : "Start a capture from Live Trace.");
}

void PoseSearchEditor::SeekReplayTimeline(const float fraction) {
    if (m_replayDecisions.empty() || !std::isfinite(fraction)) return;
    const auto begin = m_replayDecisions.begin(), end = m_replayDecisions.end();
    m_replayPlaying = false;
    if (fraction <= 0.0F) {
        m_replayOrdinal = begin->ordinal;
    } else if (fraction >= 1.0F) {
        m_replayOrdinal = m_replayDecisions.back().ordinal;
    } else {
        const double seconds = std::lerp(begin->seconds, m_replayDecisions.back().seconds, fraction);
        auto at = std::lower_bound(begin, end, seconds,
            [](const ReplayDecision& frame, const double time) { return frame.seconds < time; });
        if (at == end || (at != begin && seconds - std::prev(at)->seconds <= at->seconds - seconds)) --at;
        m_replayOrdinal = at->ordinal;
    }
    RefreshLiveTrace();
}

void PoseSearchEditor::RefreshReplayTimeline() {
    if (!m_replayTimeline) return;
    const auto oldest = m_replayInfo.oldest, newest = m_replayInfo.newest;
    const bool hasRange = m_replayDecisions.size() > 1U;
    const double begin = m_replayDecisions.empty() ? 0.0 : m_replayDecisions.front().seconds;
    const double end = m_replayDecisions.empty() ? 0.0 : m_replayDecisions.back().seconds;
    if (m_timelineOldest != oldest || m_timelineNewest != newest) {
        m_timelineOldest = oldest;
        m_timelineNewest = newest;
        std::vector<AeUiTimelineSpan> spans;
        auto hierarchy = ReplayTrackHierarchy();
        const bool tree = ae::Timeline::SupportsHierarchy();
        std::map<ClipGuid, std::string> names;
        m_replayClipTracks.clear();
        std::map<ClipGuid, std::uint32_t> sourceRows;
        if (oldest && !m_replayDecisions.empty()) {
            spans.push_back({sizeof(AeUiTimelineSpan), 0U, begin, end, "Recorded final pose", 0});
            for (const auto& clip : m_document.Clips()) {
                if (clip.clip && !clip.name.empty()) names.try_emplace(clip.clip, clip.name);
            }
            for (const auto& sample : m_replayDecisions) {
                if (!sample.decision) continue;
                const auto& frame = *sample.decision;
                for (const auto* row : {&frame.continuing, &frame.selected}) {
                    if (row->clip && !row->clipId.empty() && !names.contains(row->clip)) {
                        const auto name = ParseBuiltClipId(row->clipId)
                            ? row->clipId.substr(0U, row->clipId.rfind('@')) : row->clipId;
                        names.try_emplace(row->clip, name);
                    }
                }
            }
            ClipGuid active = 0U;
            double clipStart = begin;
            const auto closeClip = [&](const double time) {
                if (!active) return;
                const auto it = names.try_emplace(active, "Clip " + std::to_string(active)).first;
                spans.push_back({sizeof(AeUiTimelineSpan), tree ? 3U : 1U, clipStart, time, it->second.c_str(), 1});
                if (!tree) return;
                auto sourceRow = sourceRows.find(active);
                // The overview always contains every span, even if an unusually large recording hits the row cap.
                if (sourceRow == sourceRows.end() && hierarchy.size() < 128U) {
                    const auto row = static_cast<std::uint32_t>(hierarchy.size());
                    const auto track = m_replayClipTracks.emplace("clip:" + std::to_string(active),
                                                                  std::pair{active, it->second}).first;
                    hierarchy.push_back({sizeof(AeUiTimelineTrack), track->first.c_str(), track->second.second.c_str(), 3, 0});
                    sourceRow = sourceRows.emplace(active, row).first;
                }
                if (sourceRow != sourceRows.end()) {
                    spans.push_back({sizeof(AeUiTimelineSpan), sourceRow->second, clipStart, time, nullptr, 1});
                }
            };
            const PoseSearchTraceFrame* previous = nullptr;
            for (const auto& sample : m_replayDecisions) {
                const auto* frame = sample.decision.get();
                const ClipGuid playing = frame ? frame->playingClip : 0U;
                if (playing != active) {
                    closeClip(sample.seconds);
                    active = playing;
                    clipStart = sample.seconds;
                }
                // One marker per observed runtime switch, not a marker on every rendered frame that shared it.
                if (frame && frame != previous && frame->switched) {
                    spans.push_back({sizeof(AeUiTimelineSpan), 2U, sample.seconds, sample.seconds, nullptr, 2});
                }
                previous = frame;
            }
            closeClip(end);
        }
        if (tree) {
            if (m_selectedReplayTrack.starts_with("clip:") && !m_replayClipTracks.contains(m_selectedReplayTrack)) {
                m_selectedReplayTrack.clear();
            }
            m_replayTimeline.Hierarchy(begin, end, hierarchy, spans);
        } else {
            m_replayTimeline.Tracks(begin, end, ReplayTrackNames(), spans);
        }
    }
    m_replayTimeline.Enabled(hasRange && end > begin).Value(end > begin
        ? std::clamp((m_replayInfo.seconds - begin) / (end - begin), 0.0, 1.0) : 0.0);
}

PoseSearchEditor::~PoseSearchEditor() { StopLiveTrace(); }

// Controls belong to the data they inspect. In particular, a recorded pose without a
// decision is still replayable; a decision captured on an unsupported rig is not a pose.
void PoseSearchEditor::UpdateTraceReviewLayout(bool hasDecision, bool hasPose) {
    if (m_replayVisible) return;
    const auto layout = TraceReviewLayout::For(hasDecision, hasPose, bool(m_tracePathToggle), m_traceShowPaths);
    if (layout == m_traceReviewLayout) return;
    m_traceReviewLayout = layout;
    m_traceGuide.Visible(!layout.HasHistory());
    m_traceNavigation.Visible(hasDecision);
    m_traceReadouts.Visible(hasDecision);
    m_tracePathToggle.Visible(hasDecision);
    m_replayToggle.Visible(hasPose);
    const bool actionsVisible = (hasDecision && m_tracePathToggle) || (hasPose && m_replayToggle);
    m_traceReviewActions.Visible(actionsVisible);
    m_tracePathPanel.Visible(layout.paths);
    RefreshWorkspaceViewVisibility();
#ifdef __ANDROID__
    m_traceGuideScroll.Visible(!layout.HasHistory());
    m_traceReviewBar.Visible(hasDecision || actionsVisible);
    m_traceStats.Visible(layout.CostsVisible());
#else
    m_traceRows.Visible(layout.CostsVisible());
    m_traceCostsHeading.Visible(layout.CostsVisible());
    m_traceChannels.Visible(layout.CostsVisible());
#endif
}

void PoseSearchEditor::RequestTraceCapture() {
    if (m_traceCapture && m_traceCapture->Recording()) {
        StopLiveTrace();
        RefreshLiveTrace();
        return;
    }
    if (m_traceSource == 0U) return;
    const auto token = m_traceSource;
    const auto retained = TraceReviewLayout::For(m_traceView.newest != 0U, !m_replayDecisions.empty(), false, false);
    if (retained.HasHistory()) {
        const auto weak = weak_from_this();
        ae::ShowDialog("Replace recorded capture?", Dim("Starting a new capture replaces the recorded decisions and replay."),
            {{"Keep capture", true, {}},
             {"Replace capture", false, Guard(weak, [token](PoseSearchEditor& self) {
                self.BeginTraceCapture(token);
             })}});
        return;
    }
    BeginTraceCapture(token);
}

void PoseSearchEditor::BeginTraceCapture(const std::uint64_t sourceToken) {
    // The graph may have stopped while the replacement confirmation was open.
    // Never clear the frozen take before successfully arming this exact node.
    if (!m_showLiveTrace || sourceToken == 0U || sourceToken != m_traceSource ||
        (m_traceCapture && m_traceCapture->Recording())) return;
    const auto source = std::ranges::find(m_traceSources, sourceToken, &LivePoseTraceSource::token);
    if (source == m_traceSources.end()) return;
    auto capture = LivePoseTraces()->Start(sourceToken);
    m_traceStartRejected = !capture;
    if (capture) {
        m_traceCapture = std::move(capture);
        m_recordedSource = *source;
        m_traceOrdinal = 0U;
        m_replayOrdinal = 0U;
        m_replayUnavailable = false;
        if (m_replayView.SupportsReplay()) {
            m_replayDecisions.clear();
            m_timelineOldest = m_timelineNewest = 0U;
            m_selectedReplayTrack.clear();
            m_replayClipTracks.clear();
            ClearReplayTimeline(m_replayTimeline);
            m_replayInfo = {};
            m_replayUnavailable = !m_replayView.StartReplay(
                source->owner.index, source->owner.generation,
                [](void* editor, std::uint64_t ordinal, double seconds) {
                    static_cast<PoseSearchEditor*>(editor)->RememberReplayDecision(ordinal, seconds);
                }, this);
            if (!m_replayUnavailable) {
                m_replayView.Frame(0.0F, 0.85F, 0.0F, 1.75F);
            }
        }
    }
    RefreshLiveTrace();
}

void PoseSearchEditor::StopLiveTrace() {
    m_replayPlaying = false;
    m_replayView.StopReplay();
    if (m_traceCapture) m_traceCapture->Stop();
}

void PoseSearchEditor::RefreshWorkspaceViewVisibility() {
    // Plugin view textures are composited separately. Hiding only a parent
    // leaves its last viewport rectangle active on older hosts.
#ifdef __ANDROID__
    const bool showAuthoringPreview = m_authoringPage == 2;
    const bool showReplayPreview = m_replayPage == 0;
#else
    const bool showAuthoringPreview = m_authoringPage != 2;
    constexpr bool showReplayPreview = true;
#endif
    auto authoring = m_view.GetWidget();
    authoring.Visible(!m_showLiveTrace && showAuthoringPreview);
    auto paths = m_tracePathView.GetWidget();
    paths.Visible(m_showLiveTrace && !m_replayVisible && m_traceReviewLayout && m_traceReviewLayout->paths);
    auto replay = m_replayView.GetWidget();
    replay.Visible(m_showLiveTrace && m_replayVisible && showReplayPreview);
}

void PoseSearchEditor::ShowLiveTrace(bool show) {
    m_showLiveTrace = show;
    m_livePane.Visible(show);
    m_authoring.Visible(!show);
    RefreshWorkspaceViewVisibility();
    m_liveToggle.Text(show ? "Database Preview" : "Live Trace");
    if (show) {
        RefreshLiveTrace();
    } else {
        StopLiveTrace();
        m_ticked = false;
    }
}

void PoseSearchEditor::RefreshLiveTrace() {
    if (!m_showLiveTrace) return;
    m_nextTraceRefresh = std::chrono::steady_clock::now() + std::chrono::milliseconds(m_replayPlaying ? 16 : 100);
    auto sources = LivePoseTraces()->Sources();
    if (sources != m_traceSources) {
        m_traceSources = std::move(sources);
        std::vector<std::string> choices{"Choose a live source"};
        int index = 0;
        for (const auto& source : m_traceSources) {
            choices.push_back(LiveSourceName(source));
            if (source.token == m_traceSource) index = static_cast<int>(choices.size() - 1U);
        }
        index = TraceSourceSelection(index, m_traceSources.size(), bool(m_traceCapture));
        m_traceSource = index == 0 ? 0U : m_traceSources[static_cast<std::size_t>(index - 1)].token;
        m_traceSelector.Items(choices).Selected(index);
    }
    auto nextView = m_traceCapture ? m_traceCapture->Read(m_traceOrdinal) : LivePoseTraceCapture::View{};
    if (m_replayVisible) {
        RefreshReplay();
        const auto at = std::lower_bound(m_replayDecisions.begin(), m_replayDecisions.end(), m_replayInfo.displayed,
            [](const ReplayDecision& sample, const std::uint64_t ordinal) { return sample.ordinal < ordinal; });
        nextView.frame = at != m_replayDecisions.end() && at->ordinal == m_replayInfo.displayed && at->decision
                        ? std::optional<PoseSearchTraceFrame>(*at->decision) : std::nullopt;
    }
    const bool frameChanged = nextView.frame != m_traceView.frame;
    m_traceView = std::move(nextView);
    if (m_traceOrdinal != 0U && m_traceView.displayed != 0U) m_traceOrdinal = m_traceView.displayed;
    UpdateTraceReviewLayout(m_traceView.frame.has_value(), !m_replayDecisions.empty());
    m_replayStop.Visible(m_traceView.recording);
    m_traceSelector.Enabled(!m_traceSources.empty() && !m_traceView.recording);
    m_traceToggle.Enabled(m_traceSource != 0U || m_traceView.recording)
                 .Text(m_traceView.recording ? "Stop capture" : "Start capture")
                 .Icon(m_traceView.recording ? "pause" : "play");
    m_traceStatus.Text(m_traceView.recording
        ? (m_traceView.frame ? "Recording a running graph." : "Armed. Waiting for the next graph decision.")
        : m_traceStartRejected ? "Source is no longer available or another window is capturing it."
        : m_traceCapture ? (m_traceView.newest == 0U && m_replayDecisions.empty()
            ? "Capture ended before any frames were recorded."
            : !m_traceView.connected ? "Source disconnected. The capture is still available."
            : "Capture stopped. Review the recorded frames.")
        : m_traceSources.empty() ? "No live source. Play a scene with an active Pose Search node."
                                 : m_traceSource == 0U ? "Select a running node, then start capture." : "Ready. Start capture to record this node.");
    m_traceSourceLabel.Visible(m_recordedSource.has_value());
    if (m_recordedSource) {
        const std::string source = "Recorded source: " + LiveSourceName(*m_recordedSource);
        m_traceSourceLabel.Text(source).Tooltip(source);
    }
    m_traceReplayHint.Visible(m_replayUnavailable);
    m_traceBack.Enabled(!m_replayVisible && m_traceView.displayed > m_traceView.oldest);
    m_traceForward.Enabled(!m_replayVisible && m_traceView.displayed < m_traceView.newest);
    m_traceLatest.Enabled(!m_replayVisible && m_traceOrdinal != 0U && m_traceView.frame.has_value());
    m_traceSequence.Text(m_replayVisible ? "Synchronized to saved pose" : m_traceView.frame
        ? "Decision " + std::to_string(m_traceView.displayed) + " of " + std::to_string(m_traceView.newest) +
              " · Input frame " + std::to_string(m_traceView.frame->inputFrame) +
              " · Dropped " + std::to_string(m_traceView.oldest - 1U)
        : "No decisions recorded");
    if (m_replayVisible) {
        m_replayPoseTrack.Text(m_replayInfo.displayed != 0U
            ? (m_replayInfo.meshCount != 0U ? "Final pose · " : "Skeleton only · ") +
                  std::to_string(m_replayInfo.boneCount) + " bones" : "No recorded pose");
        const auto& recorded = m_traceView.frame;
        if (m_replayView.SupportsReplayTrajectories()) {
            const bool enabled = m_replayTrajectories.IsChecked();
            std::vector<PreviewTrajectorySample> samples;
            if (enabled && recorded && !recorded->queryPath.empty()) {
                samples.push_back({0.0, 0.0F, 0.0F, true, std::nullopt});
                for (const auto& point : recorded->queryPath) {
                    if (point.seconds > 1.0e-5F) {
                        samples.push_back({point.seconds, point.position[0], point.position[1], true, point.facing});
                    }
                }
            }
            m_replayView.SetReplayTrajectories(samples.size() > 1U
                ? DrawPreviewTrajectory(samples, 0.0F, TrajectoryInk::Query) : std::vector<AeViewLine>{},
                enabled);
        }
        m_replayDecisionTrack.Text(recorded
            ? std::string(recorded->switched ? "Switched · " : "Kept · ") + std::string(PoseSearchReasonName(recorded->reason))
            : "No decision at this frame");
        m_replayMatchedClip.Text(recorded ? "Selected: " + TraceClipName(recorded->selected) : "");
        m_replayContinuingClip.Text(recorded ? "Continuing: " + TraceClipName(recorded->continuing) : "");
        m_replaySearchStats.Text(recorded ? std::to_string(recorded->candidatesConsidered) +
            (recorded->candidatesConsidered == 1U ? " candidate · " : " candidates · ") +
            std::to_string(recorded->rowsEvaluated) + " rows evaluated" : "");
        RefreshReplayInspector(frameChanged || m_replayInspectorDirty);
        m_replayInspectorDirty = false;
        if (m_replayTrackName) {
            std::string label;
            std::string readout;
            if (const auto clip = m_replayClipTracks.find(m_selectedReplayTrack); clip != m_replayClipTracks.end()) {
                label = clip->second.second;
                readout = recorded && recorded->playingClip == clip->second.first
                    ? "Playing at " + TimeText(recorded->playingTimeSeconds) + " in clip"
                    : "Not playing at this frame";
            } else if (m_selectedReplayTrack == "character") {
                label = "Character track";
                readout = "Rendered pose at the playhead";
            } else if (m_selectedReplayTrack == "anim_graph") {
                label = "AnimGraph track";
                readout = "Recorded PoseDrive node data";
            } else if (m_selectedReplayTrack == "search") {
                label = "Pose Search track";
                readout = "Gold markers show recorded switches";
            } else if (m_selectedReplayTrack == "clips") {
                label = "Animation clips";
                readout = "Expand to inspect each recorded clip";
            }
            m_replayTrackName.Text(label).Tooltip(label).Visible(!label.empty());
            m_replayTrackReadout.Text(readout).Tooltip(readout).Visible(!label.empty());
        }
    }
    if (!frameChanged) return;
    if (m_traceShowPaths) RefreshTracePaths();
    const auto& frame = m_traceView.frame;
    m_traceDecision.Text(frame ? std::string(PoseSearchReasonName(frame->reason)) +
                  (frame->switched ? " · Switched" : " · No switch") +
                  (frame->searched ? (frame->fromCache ? " · Cached search" : " · Searched") : " · No search") +
                  (frame->message.empty() ? "" : "  |  " + frame->message) : "");
    m_traceRoute.Text(frame ? "Router rule  " + TraceName(frame->matchedRoute) + " → " + TraceName(frame->activeRoute) +
                             "  (requested → active)" : "");
    m_traceDatabase.Text(frame ? "Database  " + TraceName(frame->requestedDatabase) + " → " +
                                 TraceName(frame->activeDatabase) + "  (requested → active)" : "");
    m_tracePlaying.Text(frame ? "Playing  " + (frame->playingClip == 0U ? "—" : std::to_string(frame->playingClip) +
                                              " @ " + TimeText(frame->playingTimeSeconds)) +
                                " · Candidates " + std::to_string(frame->candidatesConsidered) +
                                " · Evaluated " + std::to_string(frame->rowsEvaluated) : "");
    m_traceRows.Rows(frame ? 3 : 0).Refresh();
    m_traceChannels.Rows(frame ? static_cast<int>(frame->channelCosts.size()) : 0).Refresh();
}

void PoseSearchEditor::RefreshTracePaths(const bool frameCamera) {
    if (!m_traceShowPaths || !m_tracePathView.SupportsLines()) return;
    if (!m_traceView.frame || m_traceView.frame->queryPath.empty()) {
        m_tracePathView.SetLines({});
        m_tracePathLegend.Text("No scored trajectory position samples in this decision.");
        m_tracePathRadius = 0.0F;
        return;
    }
    const auto& trace = *m_traceView.frame;
    std::vector<AeViewLine> lines;
    float extent = 0.0F;
    const auto draw = [&](const std::vector<PoseSearchTracePathPoint>& path, const TrajectoryInk ink) {
        if (path.empty()) return;
        std::vector<PreviewTrajectorySample> samples;
        samples.reserve(path.size() + 1U);
        if (std::none_of(path.begin(), path.end(), [](const auto& p) { return std::fabs(p.seconds) <= 1.0e-5F; })) {
            samples.push_back({0.0, 0.0F, 0.0F, true, std::nullopt});
        }
        for (const auto& point : path) {
            samples.push_back({point.seconds, point.position[0], point.position[1], true, point.facing});
            extent = std::max(extent, std::hypot(point.position[0], point.position[1]));
        }
        std::ranges::sort(samples, {}, &PreviewTrajectorySample::offset);
        const auto part = DrawPreviewTrajectory(samples, 0.0F, ink);
        lines.insert(lines.end(), part.begin(), part.end());
    };
    // Draw broad paths first, so coincident samples still show each colour.
    const bool kept = trace.selected.row >= 0 && trace.selected.row == trace.continuing.row;
    draw(trace.continuingPath, TrajectoryInk::Continuing);
    if (!kept) draw(trace.selectedPath, TrajectoryInk::Selected);
    draw(trace.queryPath, TrajectoryInk::Query);
    m_tracePathView.SetLines(lines);
    std::string legend = "Cyan: query";
    if (!trace.continuingPath.empty()) legend += "  |  Dashed copper: continuing";
    if (kept) legend += " (kept)";
    else if (!trace.selectedPath.empty()) legend += "  |  Jade: selected";
    m_tracePathLegend.Text(legend);
    if (frameCamera || m_tracePathRadius == 0.0F) {
        m_tracePathRadius = std::clamp(extent * 1.3F, 1.0F, 18.0F);
        m_tracePathView.Frame(0.0F, 0.07F, 0.0F, m_tracePathRadius);
    }
}

void PoseSearchEditor::SelectClip(const int row) {
    if(row<0||row>=static_cast<int>(m_document.Clips().size()))return;
    m_selected=row;
#ifdef __ANDROID__
    // A touch-scroll starts with a table press. Do not decode every clip a swipe lands on.
    if (m_authoringPage == 1 || m_authoringPage == 2) LoadPreview();
#else
    LoadPreview();
#endif
    RefreshTags();
}

void PoseSearchEditor::PreviewSelection() {
    const auto selected = m_clips.Selection();
    if (!selected.empty() && selected.front() != m_selected) SelectClip(selected.front());
    if (m_selected < 0) return;
#ifdef __ANDROID__
    ShowAuthoringPage(2);
#else
    LoadPreview();
#endif
}

void PoseSearchEditor::PreviewMatch(const int row) {
    if (row < 0 || row >= static_cast<int>(m_matches.size())) return;
    const PoseSearchMatch match = m_matches[static_cast<std::size_t>(row)];
    const std::string path = ae::ResolveGuid(match.clip);
    if (path.empty()) {
        SetStatus("The matched animation asset is missing.", true);
        return;
    }
    auto loaded = LoadPoseClip(path);
    if (!loaded || !loaded->Skeletal()) {
        SetStatus("The matched animation cannot be previewed.", true);
        return;
    }
    m_previewGuid = match.clip;
    m_previewLooping = match.looping;
    m_previewMirrored = match.mirrored;
    m_previewMirrorX = m_document.MirrorAxis() != "z";
    m_previewMirrorPairs = m_document.MirrorPairs();
    m_previewClip = std::move(loaded);
    m_time = match.time * static_cast<double>(match.speed);
    m_playing = true;
    m_ticked = false;
#ifdef __ANDROID__
    ShowAuthoringPage(2);
#endif
    TickPreview();
    SetStatus("Previewing " + match.clipName + (match.mirrored ? " · mirrored skeleton preview" : "") +
              " at " + TimeText(m_time) + ".");
}

std::shared_ptr<const PoseDatabase> PoseSearchEditor::BuiltDatabase(std::string& problem) {
    const std::filesystem::path output = m_document.OutputPath();
    std::error_code error;
    const auto stamp = std::filesystem::last_write_time(output, error);
    if (error) {
        problem = "Build the Pose Database first.";
        return nullptr;
    }
    if (!m_built || stamp != m_builtStamp) {
        PoseDatabase loaded;
        const DatabaseResult result = PoseDatabase::Load(output, loaded);
        if (!result.IsOk()) {
            problem = "The built database cannot be read: " + result.message;
            return nullptr;
        }
        m_built = std::make_shared<const PoseDatabase>(std::move(loaded));
        m_builtStamp = stamp;
    }
    return m_built;
}

void PoseSearchEditor::FindSimilar() {
    m_matches.clear();
    m_matchTable.Rows(0).Refresh();
    std::string problem;
    const auto database = BuiltDatabase(problem);
    if (!database) { m_searchSummary.Text(problem); return; }
    std::string queryName;
    for (const DocumentClip& clip : m_document.Clips()) {
        if (clip.clip == m_previewGuid) queryName = MakeBuiltClipId(clip.name, clip.clip);
    }
    const auto& clips = database->Clips();
    const auto queryClip = std::ranges::find_if(clips, [&](const DatabaseClip& clip) { return clip.id == queryName; });
    if (m_previewGuid == 0U || queryClip == clips.end()) {
        m_searchSummary.Text("The previewed clip is not in this build. Enable it and rebuild the database.");
        return;
    }
    const auto clipIndex = static_cast<std::uint32_t>(queryClip - clips.begin());
    std::int64_t queryRow = -1;
    double nearest = 1.0e30;
    for (std::uint32_t row = 0U; row < database->SampleCount(); ++row) {
        const DatabaseSample sample = database->Sample(row);
        const double gap = std::abs(static_cast<double>(sample.time) - m_time);
        if (sample.clip == clipIndex && gap < nearest) { nearest = gap; queryRow = row; }
    }
    if (queryRow < 0) { m_searchSummary.Text("The previewed clip has no indexed poses."); return; }
    std::vector<float> features(database->Dimensions());
    if (!database->ReadRow(static_cast<std::uint32_t>(queryRow), features)) {
        m_searchSummary.Text("The query pose could not be read."); return;
    }
    SearchQuery query;
    query.features = features;
    query.k = 32U;
    query.normalized = true;
    if (!m_filterTag.empty()) {
        const auto tag = std::ranges::find(database->Schema().tags, m_filterTag);
        if (tag == database->Schema().tags.end()) {
            m_searchSummary.Text("The selected tag is not in the built schema. Rebuild the database.");
            return;
        }
        const auto bit = static_cast<std::size_t>(tag - database->Schema().tags.begin());
        query.filter.requireAll = 1U << bit;
    }
    std::vector<SearchHit> hits(query.k);
    const SearchOutcome outcome = SearchPoseDatabase(*database, query, hits);
    if (!outcome.IsOk()) { m_searchSummary.Text("Search failed: " + outcome.message); return; }
    const double queryTime = database->Sample(static_cast<std::uint32_t>(queryRow)).time;
    for (std::uint32_t i = 0U; i < outcome.found && m_matches.size() < 32U; ++i) {
        const DatabaseSample sample = database->Sample(hits[i].row);
        if (sample.clip == clipIndex && std::abs(static_cast<double>(sample.time) - queryTime) < 0.15) continue;
        const DatabaseClip& clip = clips[sample.clip];
        const auto guid = ParseBuiltClipId(clip.id);
        if (!guid) continue;
        PoseSearchMatch match;
        match.row = hits[i].row;
        const std::size_t at = clip.id.rfind('@');
        match.clipName = at == std::string::npos ? clip.id : clip.id.substr(0U, at);
        match.clip = *guid;
        match.looping = clip.looping;
        match.mirrored = clip.mirrored;
        match.speed = clip.speed;
        match.time = sample.time;
        match.cost = hits[i].distance;
        m_matches.push_back(std::move(match));
    }
    m_matchTable.Rows(static_cast<int>(m_matches.size())).Refresh();
    const std::string filter = m_filterTag.empty() ? std::string{} : " · tag " + m_filterTag;
    char summary[180];
    std::snprintf(summary, sizeof(summary), "%zu candidates from %u indexed poses; query %.2f s%s.",
                  m_matches.size(), database->SampleCount(), queryTime, filter.c_str());
    m_searchSummary.Text(summary);
}

void PoseSearchEditor::LoadPreview() {
    m_loadedAuthoringRow = m_selected;
    m_previewClip.reset();m_previewGuid=0U;m_previewLooping=false;m_previewMirrored=false;m_time=0.0;m_ticked=false;
    if(m_selected<0||m_selected>=static_cast<int>(m_document.Clips().size()))return;
    const auto& clip=m_document.Clips()[static_cast<std::size_t>(m_selected)];
    const std::string path=ae::ResolveGuid(clip.clip);
    if(path.empty()){SetStatus("Missing clip: " + clip.name, true);return;}
    auto loaded=LoadPoseClip(path);
    if(!loaded||!loaded->Skeletal()){SetStatus("Cannot preview " + clip.name + ": no readable skeletal animation.", true);return;}
    SetStatus("Preview: " + clip.name);
    m_previewClip=std::move(loaded);
    m_previewGuid=clip.clip;
    m_previewLooping=clip.looping;
    m_previewMirrored=false;
    m_previewMirrorX=m_document.MirrorAxis()!="z";
    m_previewMirrorPairs=m_document.MirrorPairs();
    float top=1.0F,bottom=0.0F;
    for(const auto& joint:Api::SamplePose(*m_previewClip,0.0,clip.looping)){top=std::max(top,joint.y);bottom=std::min(bottom,joint.y);}
    const float height=std::max(0.5F,top-bottom);
    m_view.Frame(0.0F,bottom+height*0.5F,0.0F,height*0.62F);
    TickPreview();
}

void PoseSearchEditor::TickPreview() {
    if(!m_previewClip){m_view.SetLines({});m_view.SetBones({});if(m_clock)m_clock.Text("0.00 / 0.00 s");if(m_play)m_play.Icon(m_playing?"pause":"play");return;}
    const auto now=std::chrono::steady_clock::now();
    const double dt=m_ticked?std::min(0.25,std::chrono::duration<double>(now-m_lastTick).count()):0.0;
    m_lastTick=now;m_ticked=true;
    const double duration=std::max(0.001,m_previewClip->Duration());
    if(m_playing&&!m_seeking){m_time+=dt;if(m_previewLooping)m_time=std::fmod(m_time,duration);else m_time=std::min(m_time,duration);}
    m_view.SetLines(m_view.SupportsLines() && m_trajectoryBox.IsChecked()
        ? PreviewTrajectory(*m_previewClip, m_document.Schema(), m_time, m_previewLooping, 0.0F,
                            m_previewMirrored && m_previewMirrorX, m_previewMirrored && !m_previewMirrorX)
        : std::vector<AeViewLine>{});
    auto pose=m_bonesBox.IsChecked() ? Api::SamplePose(*m_previewClip,m_time,m_previewLooping)
                                     : std::vector<Api::PosedJoint>{};
    if(m_previewMirrored)Api::MirrorPreviewPose(pose,m_previewClip->Bones(),m_previewMirrorPairs,m_previewMirrorX);
    std::vector<AeViewBone> bones;bones.reserve(pose.size());
    float ox=0.0F,oz=0.0F;
    for(const auto& joint:pose)if(joint.parent<0){ox=joint.x;oz=joint.z;break;}
    const auto& sourceBones=m_previewClip->Bones();
    for(std::size_t i=0;i<pose.size()&&i<sourceBones.size();++i){
        const auto& joint=pose[i];if(joint.parent<0||static_cast<std::size_t>(joint.parent)>=pose.size())continue;
        const auto& parent=pose[static_cast<std::size_t>(joint.parent)];
        AeViewBone bone{};bone.head[0]=parent.x-ox;bone.head[1]=parent.y;bone.head[2]=parent.z-oz;
        bone.tail[0]=joint.x-ox;bone.tail[1]=joint.y;bone.tail[2]=joint.z-oz;
        const bool feature=std::ranges::any_of(m_document.Schema().channels,[&](const FeatureChannel& c){return c.joint==sourceBones[i].name||c.otherJoint==sourceBones[i].name;});
        bone.hasColor=1;bone.color[0]=feature?1.0F:0.38F;bone.color[1]=feature?0.72F:0.64F;bone.color[2]=feature?0.20F:0.96F;
        bones.push_back(bone);
    }
    m_view.SetBones(bones);
    if(m_scrubber&&!m_seeking)m_scrubber.Value(duration>0.0?m_time/duration:0.0);
    if(m_play)m_play.Icon(m_playing?"pause":"play");
    if(m_clock)m_clock.Text(TimeText(m_time)+" / "+TimeText(duration));
}

void PoseSearchEditor::RefreshTags() {
    if(!m_tags)return;m_tags.Clear();
    if(m_selected<0||m_selected>=static_cast<int>(m_document.Clips().size())){m_tags.Add(Dim("Select an animation."));return;}
    const auto& clip=m_document.Clips()[static_cast<std::size_t>(m_selected)];
    m_tags.Add(Heading(clip.name));
    for(const auto& tag:m_document.Schema().tags){
        const bool present=std::ranges::find(clip.tags,tag)!=clip.tags.end();
        auto row=ae::HBox(5.0);row.Add(ae::Label(present?"✓":"—"),Center());row.Add(ae::Label(tag),Center());
        row.Add(Dim(present?"Assigned":"Not assigned"),ae::Slot::Aligned(AE_ALIGN_END,AE_ALIGN_CENTER).Stretch(1.0F));m_tags.Add(row);
    }
    if(m_document.Schema().tags.empty())m_tags.Add(Dim("The schema has no tags."));
}

void PoseSearchEditor::Refresh() {
    if (m_shownRevision == m_revision) return;
    m_shownRevision = m_revision;
    m_clips.Rows(static_cast<int>(m_document.Clips().size())).Refresh();
    m_clipSummary.Text(m_document.Clips().empty() ? "No clips. Choose a library in Pose Database."
        : std::to_string(m_document.EnabledClipCount())+" of "+std::to_string(m_document.Clips().size())+" clips searchable");
    m_save.Enabled(m_document.IsDirty());m_undo.Enabled(m_document.CanUndo());m_redo.Enabled(m_document.CanRedo());
    if(m_selected!=m_shownSelected){m_shownSelected=m_selected;RefreshTags();}
}

void PoseSearchEditor::Frame() {
#ifdef __ANDROID__
    constexpr int movement = 3;
    const bool showPreview = m_authoringPage == 2;
#else
    constexpr int movement = 2;
    const bool showPreview = m_authoringPage != movement;
#endif
    if (!m_showLiveTrace && m_authoringPage == movement && m_movement) m_movement->Refresh();
    if (m_showLiveTrace) {
        if (std::chrono::steady_clock::now() >= m_nextTraceRefresh) RefreshLiveTrace();
    } else if (showPreview) {
        TickPreview();
    }
    Refresh();
    if(m_document.IsDirty()!=m_shownDirty){m_shownDirty=m_document.IsDirty();if(m_onDirty)m_onDirty(m_shownDirty);}
}
void PoseSearchEditor::Changed(){++m_revision;Refresh();if(m_document.IsDirty()!=m_shownDirty){m_shownDirty=m_document.IsDirty();if(m_onDirty)m_onDirty(m_shownDirty);}}
void PoseSearchEditor::SetStatus(const std::string& text,bool error){if(m_status)m_status.Text(text).Color(error?"error":"dim");}
void PoseSearchEditor::Save(){const auto r=m_document.Save();SetStatus(r.IsOk()?"Pose Database saved.":r.message,!r.IsOk());Changed();}
std::vector<ae::MenuItem> PoseSearchEditor::Menus(){auto w=weak_from_this();return{
    ae::MenuItem::Submenu("File",{ae::MenuItem::Item("Save",Guard(w,[](PoseSearchEditor& s){s.Save();}),"Ctrl+S","save"),
        ae::MenuItem::Item("Close Pose Search",Guard(w,[](PoseSearchEditor& s){
            s.RequestClose([path=s.m_path]{Close(path);});
        }))}),
    ae::MenuItem::Submenu("Edit",{ae::MenuItem::Item("Undo",Guard(w,[](PoseSearchEditor& s){if(s.m_document.Undo())s.Changed();}),"Ctrl+Z","undo"),
                                  ae::MenuItem::Item("Redo",Guard(w,[](PoseSearchEditor& s){if(s.m_document.Redo())s.Changed();}),"Ctrl+Y","redo")})};}
void PoseSearchEditor::RequestClose(std::function<void()> closed){
    if(!Dirty()){StopLiveTrace();if(closed)closed();return;}if(m_closeAsked)return;m_closeAsked=true;auto w=weak_from_this();
    ae::ShowDialog("Unsaved Pose Search Changes",Dim("Save database and movement changes before closing?"),{
        {"Cancel",false,Guard(w,[](PoseSearchEditor& s){s.m_closeAsked=false;})},
        {"Discard",true,Guard(w,[closed](PoseSearchEditor& s){s.m_closeAsked=false;s.StopLiveTrace();if(closed)closed();})},
        {"Save",true,Guard(w,[closed](PoseSearchEditor& s){s.m_closeAsked=false;s.Save();if(!s.Dirty()){s.StopLiveTrace();if(closed)closed();}})}});
}
bool OpenPoseSearchInWindow(const std::string& path){
    if(auto i=Windows().find(path);i!=Windows().end()){i->second.window.Focus();return true;}
    Closed().clear();auto editor=std::make_shared<PoseSearchEditor>(path);
    if(!editor->Start()){ae::Plugin::Log(AE_LOG_ERROR,"PoseDrive",editor->Error());return false;}
    ae::WindowSpec spec;spec.title="Pose Search - "+PathToUtf8(PathFromUtf8(path).filename());spec.tabName="Pose Search: "+PathToUtf8(PathFromUtf8(path).stem());
    spec.icon="pose_database";spec.width=1500;spec.height=900;spec.body=editor->Body();spec.toolbar=editor->Toolbar();spec.menus=editor->Menus();
    std::weak_ptr<PoseSearchEditor> weak=editor;spec.onFrame=[weak]{if(auto p=weak.lock())p->Frame();};
    spec.onCloseRequested=[weak,path]{if(auto p=weak.lock())p->RequestClose([path]{Close(path);});};
    auto window=ae::Window::Open(std::move(spec));if(!window)return false;
    editor->OnDirtyChanged([weak,path](bool dirty){if(weak.lock()){auto i=Windows().find(path);if(i!=Windows().end())i->second.window.SetDirty(dirty);}});
    Windows()[path]={std::move(editor),window};window.Focus();return true;
}
void ShutdownPoseSearchEditor(){for(auto& [path,w]:Windows())w.window.Close();Windows().clear();Closed().clear();}

} // namespace AE::PoseDrive
