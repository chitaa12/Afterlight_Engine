// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "posedrive_schema_editor.h"
#include "posedrive_editor_io.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <string_view>
#include <type_traits>
#include <utility>

namespace AE::PoseDrive {
namespace {
constexpr std::array<ChannelKind, 15> Kinds{
    ChannelKind::JointPosition, ChannelKind::JointVelocity, ChannelKind::RootVelocity, ChannelKind::TrajectoryPosition,
    ChannelKind::TrajectoryFacing, ChannelKind::FacingAngle, ChannelKind::ClipTime, ChannelKind::JointDistance,
    ChannelKind::JointRotation, ChannelKind::JointAcceleration, ChannelKind::AngularVelocity, ChannelKind::FootContact,
    ChannelKind::GaitPhase, ChannelKind::TimeToMarker, ChannelKind::CurveValue};
// Keep storage identifiers stable; present human-readable feature names in the editor.
std::string FeatureName(ChannelKind kind) {
    std::string name;
    for (const unsigned char ch : ChannelKindName(kind)) {
        if (std::isupper(ch) && !name.empty()) name.push_back(' ');
        name.push_back(static_cast<char>(name.empty() ? std::toupper(ch) : std::tolower(ch)));
    }
    return name;
}
std::string Trim(std::string_view s) {
    std::size_t a=0,b=s.size(); while(a<b&&std::isspace(static_cast<unsigned char>(s[a])))++a;
    while(b>a&&std::isspace(static_cast<unsigned char>(s[b-1])))--b; return std::string(s.substr(a,b-a));
}
std::vector<std::string> Split(std::string_view s) {
    std::vector<std::string> v; std::size_t a=0;
    while(a<=s.size()){auto b=s.find(',',a);if(b==s.npos)b=s.size();auto x=Trim(s.substr(a,b-a));if(!x.empty())v.push_back(x);if(b==s.size())break;a=b+1;}return v;
}
bool Number(std::string_view s,float& out){auto t=Trim(s);if(t.empty())return false;char* e=nullptr;float v=std::strtof(t.c_str(),&e);if(e!=t.c_str()+t.size()||!std::isfinite(v))return false;out=v;return true;}
std::string F(float v){char b[32];std::snprintf(b,sizeof(b),"%g",static_cast<double>(v));return b;}
std::string Join(const std::vector<std::string>& v){std::string s;for(const auto& x:v)s+=(s.empty()?"":", ")+x;return s;}
std::string Offsets(const std::vector<float>& v){std::string s;for(float x:v)s+=(s.empty()?"":", ")+F(x);return s;}
template<class T>
std::string NextId(const char* prefix, const std::vector<T>& items) {
    for (std::size_t n = 1;; ++n) {
        auto id = std::string(prefix) + std::to_string(n);
        if (std::none_of(items.begin(), items.end(), [&](const T& item) { return item.id == id; })) return id;
    }
}
ae::Widget Label(const std::string& s){auto w=ae::Label(s);w.Font("small").Color("dim");return w;}
ae::Slot Center(){return ae::Slot::Aligned(AE_ALIGN_START,AE_ALIGN_CENTER);}
ae::Widget Row(const std::string& name,const ae::Widget& field){auto r=ae::HBox(8);auto l=ae::Label(name);l.FixedWidth(110).Color("dim");r.Add(l,Center());r.Add(field,ae::Slot::Fill().Stretch(1));return r;}
template<class Fn>
[[nodiscard]] auto Guard(const std::weak_ptr<SchemaEditor>& weak, Fn fn) {
    return [weak, fn = std::move(fn)](auto&&... args) {
        using Result = std::invoke_result_t<const Fn&, SchemaEditor&, decltype(args)&...>;
        if (const std::shared_ptr<SchemaEditor> editor = weak.lock()) {
            return fn(*editor, args...);
        }
        if constexpr (!std::is_void_v<Result>) return Result{};
    };
}
struct OpenWindow{std::shared_ptr<SchemaEditor> editor;ae::Window window;};
std::map<std::string,OpenWindow>& Windows(){static std::map<std::string,OpenWindow> v;return v;}
std::vector<std::shared_ptr<SchemaEditor>>& Closed(){static std::vector<std::shared_ptr<SchemaEditor>> v;return v;}
void Close(const std::string& path){auto i=Windows().find(path);if(i==Windows().end())return;i->second.window.Close();Closed().push_back(std::move(i->second.editor));Windows().erase(i);}
} // namespace

SchemaEditor::SchemaEditor(std::string path):m_path(std::move(path)),m_document(MakeEditorIo()){}
bool SchemaEditor::Start(){auto r=m_document.Open(PathFromUtf8(m_path));if(!r.IsOk()){m_error=r.message;return false;}return true;}
ae::Widget SchemaEditor::Toolbar(){auto toolbar=BuildToolbar();m_shownRevision=0U;Refresh();return toolbar;}
ae::Widget SchemaEditor::Body(bool withToolbar){
    auto root = ae::VBox();
    if (withToolbar) root.Add(ae::Panel().Add(BuildToolbar()));
    const auto weak = weak_from_this();
    auto navigation = ae::HBox(8);
    navigation.Padding(6);
    auto sections = ae::Segmented({"Channels", "Groups"}, 0);
    sections.MinHeight(36).OnChanged(Guard(weak, [](SchemaEditor& self, const ae::Event& event) {
        self.m_pages.Selected(event.row == 1 ? 1 : 0);
    }));
    navigation.Add(sections, Center());
    auto settings = ae::Button("Settings", "settings");
    settings.MinHeight(36).Tooltip("Edit the root joint, sample rate, forward axis and tag names.");
    settings.OnClick(Guard(weak, [](SchemaEditor& self) { self.EditSettings(); }));
    navigation.Add(settings, Center());
    root.Add(ae::Panel().Add(navigation));
    m_pages = ae::Stack();
    m_pages.Add(BuildChannels());
    m_pages.Add(BuildGroups());
    m_pages.Selected(0);
    root.Add(m_pages, ae::Slot::Fill());
    m_summary = Label("");
    root.Add(m_summary);
    m_status = Label(""); m_status.Visible(false);
    root.Add(m_status);
    m_shownRevision = 0U;
    Refresh();
    return root;
}
ae::Widget SchemaEditor::BuildToolbar(){
    auto row=ae::HBox(4);row.Padding(4);auto weak=weak_from_this();
    m_save=ae::ToolButton("save","Save Pose Schema","Save");m_save.OnClick(Guard(weak,[](SchemaEditor& s){s.Save();}));row.Add(m_save,Center());
    m_undo=ae::ToolButton("undo","Undo");m_undo.OnClick(Guard(weak,[](SchemaEditor& s){if(s.m_document.Undo())s.Changed();}));row.Add(m_undo,Center());
    m_redo=ae::ToolButton("redo","Redo");m_redo.OnClick(Guard(weak,[](SchemaEditor& s){if(s.m_document.Redo())s.Changed();}));row.Add(m_redo,Center());
    return row;
}
ae::Widget SchemaEditor::BuildChannels(){
    auto col = ae::VBox(6); col.Padding(8);
    auto head = ae::HBox(6);
    auto weak = weak_from_this();
    auto add = ae::Button("Add channel", "plus");
    add.MinHeight(36).OnClick(Guard(weak, [](SchemaEditor& self) { self.EditChannel(-1); }));
    m_channelEdit = ae::Button("Edit");
    m_channelEdit.MinHeight(36).OnClick(Guard(weak, [](SchemaEditor& self) {
        const int row = self.SelectedRow(false); if (row >= 0) self.EditChannel(row);
    }));
    m_channelRemove = ae::Button("Remove");
    m_channelRemove.MinHeight(36).OnClick(Guard(weak, [](SchemaEditor& self) { self.RemoveChannel(self.SelectedRow(false)); }));
    head.Add(add, Center()).Add(m_channelEdit, Center()).Add(m_channelRemove, Center());
    col.Add(head);
    m_channelEmpty = Label("No features yet. Add a channel to define what Pose Search matches.");
    col.Add(m_channelEmpty);
    m_channels.Columns({{"id","Channel",154,60,AE_ALIGN_START},{"kind","Feature",150,65,AE_ALIGN_START},{"joint","Joint",95,50,AE_ALIGN_START},{"offsets","Offsets (s)",85,50,AE_ALIGN_START},{"weight","Weight",60,40,AE_ALIGN_START}});
    m_channels.OnSelect(Guard(weak, [](SchemaEditor& self) { self.RefreshActions(); }));
    m_channels.Cells(Guard(weak,[](SchemaEditor& s,int row,int column)->std::string{const auto& v=s.m_document.Schema().channels;if(row<0||row>=static_cast<int>(v.size()))return{};const auto& c=v[static_cast<std::size_t>(row)];switch(column){case 0:return c.id;case 1:return FeatureName(c.kind);case 2:return c.joint;case 3:return Offsets(c.offsetsSeconds);default:return F(c.weight);}}));
    m_channels.OnActivate(Guard(weak,[](SchemaEditor& s,const ae::Event& e){s.EditChannel(e.row);}));
    m_channels.OnContext(Guard(weak,[](SchemaEditor& s,const ae::Event& e){const int row=e.row;if(row<0)return;std::vector<ae::MenuItem> items{
        ae::MenuItem::Item("Edit...",[w=s.weak_from_this(),row]{if(auto p=w.lock())p->EditChannel(row);},"","settings"),
        ae::MenuItem::Item("Remove",[w=s.weak_from_this(),row]{if(auto p=w.lock())p->RemoveChannel(row);},"","trash")};ae::ShowMenu(items,e.x,e.y);}));
    col.Add(m_channels,ae::Slot::Fill());return col;
}
ae::Widget SchemaEditor::BuildGroups(){
    auto col = ae::VBox(6); col.Padding(8);
    auto head = ae::HBox(6);
    auto weak = weak_from_this();
    auto add = ae::Button("Add group", "plus");
    add.MinHeight(36).OnClick(Guard(weak, [](SchemaEditor& self) { self.EditGroup(-1); }));
    m_groupEdit = ae::Button("Edit");
    m_groupEdit.MinHeight(36).OnClick(Guard(weak, [](SchemaEditor& self) {
        const int row = self.SelectedRow(true); if (row >= 0) self.EditGroup(row);
    }));
    m_groupRemove = ae::Button("Remove");
    m_groupRemove.MinHeight(36).OnClick(Guard(weak, [](SchemaEditor& self) { self.RemoveGroup(self.SelectedRow(true)); }));
    head.Add(add, Center()).Add(m_groupEdit, Center()).Add(m_groupRemove, Center());
    col.Add(head);
    m_groupEmpty = Label("No groups yet. Groups give related channels a shared weight.");
    col.Add(m_groupEmpty);
    m_groups.Columns({{"id","Group",120,60,AE_ALIGN_START},{"weight","Weight",70,45,AE_ALIGN_START},{"channels","Channels",220,80,AE_ALIGN_START}});
    m_groups.OnSelect(Guard(weak, [](SchemaEditor& self) { self.RefreshActions(); }));
    m_groups.Cells(Guard(weak,[](SchemaEditor& s,int row,int column)->std::string{const auto& v=s.m_document.Schema().groups;if(row<0||row>=static_cast<int>(v.size()))return{};const auto& g=v[static_cast<std::size_t>(row)];if(column==0)return g.id;if(column==1)return F(g.weight);return Join(g.channels);}));
    m_groups.OnActivate(Guard(weak,[](SchemaEditor& s,const ae::Event& e){s.EditGroup(e.row);}));
    m_groups.OnContext(Guard(weak,[](SchemaEditor& s,const ae::Event& e){int row=e.row;if(row<0)return;std::vector<ae::MenuItem> items{ae::MenuItem::Item("Edit...",[w=s.weak_from_this(),row]{if(auto p=w.lock())p->EditGroup(row);},"","settings"),ae::MenuItem::Item("Remove",[w=s.weak_from_this(),row]{if(auto p=w.lock())p->RemoveGroup(row);},"","trash")};ae::ShowMenu(items,e.x,e.y);}));
    col.Add(m_groups,ae::Slot::Fill());return col;
}
void SchemaEditor::EditSettings(){
    const auto schema=m_document.Schema();const auto id=ae::TextInput(schema.id,"Schema id");const auto rate=ae::TextInput(F(schema.sampleRate),"Samples per second");
    const auto root=ae::TextInput(schema.rootJoint,"Root joint");const auto axis=ae::TextInput(F(schema.forwardAxis.x)+", "+F(schema.forwardAxis.y)+", "+F(schema.forwardAxis.z),"X, Y, Z");
    const auto tags=ae::TextInput(Join(schema.tags),"Comma-separated tags");auto form=ae::VBox(6);form.Padding(8);
    form.Add(Row("Id",id));form.Add(Row("Sample rate",rate));form.Add(Row("Root joint",root));form.Add(Row("Forward axis",axis));form.Add(Row("Tags",tags));
    auto weak=weak_from_this();ae::ShowDialog("Schema Settings",form,{{"Cancel",false,{}},{"Apply",true,Guard(weak,[id,rate,root,axis,tags](SchemaEditor& s){
        float hz=0,x=0,y=0,z=0;auto a=Split(axis.GetText());if(!Number(rate.GetText(),hz)||a.size()!=3||!Number(a[0],x)||!Number(a[1],y)||!Number(a[2],z)){s.SetStatus("Invalid sample rate or forward axis.",true);return;}
        s.m_document.Edit([&](PoseSchema& p){p.id=Trim(id.GetText());p.sampleRate=hz;p.rootJoint=Trim(root.GetText());p.forwardAxis=Math::Vector3{x,y,z};p.tags=Split(tags.GetText());});s.Changed();
    })}});
}
void SchemaEditor::EditChannel(int row){
    const auto& all=m_document.Schema().channels;const bool fresh=row<0||row>=static_cast<int>(all.size());FeatureChannel old;if(fresh)old.id=NextId("channel", all);else old=all[static_cast<std::size_t>(row)];
    std::vector<std::string> names;int selected=0;for(std::size_t i=0;i<Kinds.size();++i){names.emplace_back(FeatureName(Kinds[i]));if(Kinds[i]==old.kind)selected=static_cast<int>(i);}
    const auto id=ae::TextInput(old.id,"Unique id");auto kind=ae::Combo(names,selected);const auto joint=ae::TextInput(old.joint,"Joint");const auto other=ae::TextInput(old.otherJoint,"Second joint");
    const auto offsets=ae::TextInput(Offsets(old.offsetsSeconds),"Offsets in seconds");const auto weight=ae::TextInput(F(old.weight),"Weight");const auto height=ae::TextInput(F(old.height),"Foot contact height");
    const auto signal = ae::TextInput(old.signal, "Marker or curve");
    const auto horizon = ae::TextInput(F(old.horizon), "Marker horizon");
    constexpr std::array<std::uint32_t, 5> alignments{1U, 2U, 4U, 8U, 16U};
    const auto oldAlignment = std::ranges::find(alignments, old.alignTo);
    const int alignmentIndex = oldAlignment == alignments.end() ? 0 : static_cast<int>(oldAlignment - alignments.begin());
    const auto align = ae::Combo({"1", "2", "4", "8", "16"}, alignmentIndex);
    auto form = ae::VBox(5); form.Padding(8);
    auto jointRow = Row("Joint", joint), otherRow = Row("Second joint", other), heightRow = Row("Height (m)", height);
    auto signalRow = Row("Marker / curve", signal), horizonRow = Row("Horizon (s)", horizon);
    auto showFields = [jointRow, otherRow, heightRow, signalRow, horizonRow](const int index) mutable {
        if (index < 0 || index >= static_cast<int>(Kinds.size())) return;
        const auto k = Kinds[static_cast<std::size_t>(index)];
        jointRow.Visible(ChannelKindUsesJoint(k)); otherRow.Visible(ChannelKindUsesOtherJoint(k));
        heightRow.Visible(k == ChannelKind::FootContact); signalRow.Visible(ChannelKindUsesSignal(k));
        horizonRow.Visible(k == ChannelKind::TimeToMarker);
    };
    form.Add(Row("Channel ID", id)).Add(Row("Feature", kind)).Add(jointRow).Add(otherRow).Add(heightRow)
        .Add(signalRow).Add(horizonRow).Add(Row("Offsets (s)", offsets)).Add(Row("Weight", weight)).Add(Row("Alignment", align));
    showFields(selected);
    kind.OnChanged([showFields](const ae::Event& event) mutable { showFields(event.row); });
    const auto weak = weak_from_this();
    ae::ShowDialog(fresh ? "Add Feature Channel" : "Edit Feature Channel", form,
                   {{"Cancel", false, {}},
                    {fresh ? "Add" : "Apply", true,
                     Guard(weak, [row, fresh, id, kind, joint, other, offsets, weight, height, signal, horizon,
                                  align, alignments](SchemaEditor& s) {
                         FeatureChannel c;
                         c.id = Trim(id.GetText());
                         c.kind = Kinds[static_cast<std::size_t>(
                             std::clamp(kind.SelectedIndex(), 0, static_cast<int>(Kinds.size() - 1U)))];
                         if (ChannelKindUsesJoint(c.kind)) {
                             c.joint = Trim(joint.GetText());
                         }
                         if (ChannelKindUsesOtherJoint(c.kind)) {
                             c.otherJoint = Trim(other.GetText());
                         }
                         if (ChannelKindUsesSignal(c.kind)) {
                             c.signal = Trim(signal.GetText());
                         }
                         if (!Number(weight.GetText(), c.weight) ||
                             (c.kind == ChannelKind::FootContact && !Number(height.GetText(), c.height)) ||
                             (c.kind == ChannelKind::TimeToMarker && !Number(horizon.GetText(), c.horizon))) {
                             s.SetStatus("Channel weight, foot height and marker horizon must be numbers when used.", true);
                             return;
                         }
                         const int alignment = align.SelectedIndex();
                         if (alignment < 0 || static_cast<std::size_t>(alignment) >= alignments.size()) {
                             s.SetStatus("Pick a channel alignment.", true);
                             return;
                         }
                         c.alignTo = alignments[static_cast<std::size_t>(alignment)];
                         // The field replaces the authored list; a fresh channel starts with one zero offset.
                         c.offsetsSeconds.clear();
                         for (const auto& item : Split(offsets.GetText())) {
                             float value = 0.0F;
                             if (!Number(item, value)) {
                                 s.SetStatus("Invalid channel offset.", true);
                                 return;
                             }
                             c.offsetsSeconds.push_back(value);
                         }
                         if (c.offsetsSeconds.empty()) {
                             c.offsetsSeconds.push_back(0.0F);
                         }
                         const auto result = s.m_document.SetChannel(fresh ? -1 : row, c);
                         if (!result.IsOk()) { s.SetStatus(result.message, true); return; }
                         s.SetStatus("", false);
                         s.Changed();
                     })}});
}
void SchemaEditor::RemoveChannel(int row) {
    const auto& channels = m_document.Schema().channels;
    if (row < 0 || static_cast<std::size_t>(row) >= channels.size()) return;
    const auto id = channels[static_cast<std::size_t>(row)].id;
    ae::ShowDialog("Remove channel?", Label(id + " will also be removed from its group. Empty groups are removed."),
        {{"Cancel", false, {}}, {"Remove", true, Guard(weak_from_this(), [id](SchemaEditor& self) {
            self.m_document.Edit([&](PoseSchema& p) {
                std::erase_if(p.channels, [&](const FeatureChannel& c) { return c.id == id; });
                for (auto& g : p.groups) std::erase(g.channels, id);
                std::erase_if(p.groups, [](const ChannelGroup& g) { return g.channels.empty(); });
            });
            self.Changed();
        })}});
}
void SchemaEditor::EditGroup(int row){
    const auto& schema = m_document.Schema();
    const bool fresh = row < 0 || static_cast<std::size_t>(row) >= schema.groups.size();
    ChannelGroup old;
    if (fresh) old.id = NextId("group", schema.groups);
    else old = schema.groups[static_cast<std::size_t>(row)];
    const auto id = ae::TextInput(old.id, "Unique group ID");
    const auto weight = ae::TextInput(F(old.weight), "Group weight");
    auto form = ae::VBox(6); form.Padding(8);
    form.Add(Row("Group ID", id)).Add(Row("Weight", weight)).Add(Label("Channels in this group"));
    auto list = ae::VBox(3);
    std::vector<std::pair<std::string, ae::Widget>> picks;
    for (const auto& channel : schema.channels) {
        const bool member = std::ranges::find(old.channels, channel.id) != old.channels.end();
        const auto other = std::find_if(schema.groups.begin(), schema.groups.end(), [&](const ChannelGroup& group) {
            return (fresh || &group != &schema.groups[static_cast<std::size_t>(row)]) &&
                   std::ranges::find(group.channels, channel.id) != group.channels.end();
        });
        const bool available = other == schema.groups.end();
        auto check = ae::CheckBox(available ? channel.id : channel.id + " (" + other->id + ")", member);
        check.MinHeight(32).Enabled(available);
        list.Add(check);
        if (available) picks.emplace_back(channel.id, check);
    }
    if (picks.empty()) list.Add(Label("No available channels. Add one or edit another group."));
    auto scroll = ae::Scroll();
    scroll.FixedHeight(std::clamp(35.0 * static_cast<double>(schema.channels.size()), 44.0, 146.0)).Add(list);
    form.Add(scroll);
    ae::ShowDialog(fresh ? "Add Channel Group" : "Edit Channel Group", form,
        {{"Cancel", false, {}}, {fresh ? "Add" : "Apply", true,
         Guard(weak_from_this(), [row, fresh, id, weight, original = old.channels, picks](SchemaEditor& self) {
             ChannelGroup group;
             group.id = Trim(id.GetText());
             if (group.id.empty() || !Number(weight.GetText(), group.weight)) {
                 self.SetStatus("Enter a group ID and a numeric weight.", true); return;
             }
             // Preserve the order of existing members if nothing was changed.
             for (const auto& member : original) {
                 if (std::ranges::any_of(picks, [&](const auto& pick) { return pick.first == member && pick.second.IsChecked(); }))
                     group.channels.push_back(member);
             }
             for (const auto& [key, check] : picks) {
                 if (check.IsChecked() && std::ranges::find(group.channels, key) == group.channels.end()) group.channels.push_back(key);
             }
             if (group.channels.empty()) { self.SetStatus("Pick at least one channel for the group.", true); return; }
             const auto& existing = self.m_document.Schema().groups;
             for (std::size_t i = 0; i < existing.size(); ++i) {
                 if (static_cast<int>(i) != row && existing[i].id == group.id) {
                     self.SetStatus("A group already uses this ID: " + group.id, true); return;
                 }
             }
             self.m_document.Edit([&](PoseSchema& p) {
                 if (fresh) p.groups.push_back(group);
                 else if (row >= 0 && static_cast<std::size_t>(row) < p.groups.size()) p.groups[static_cast<std::size_t>(row)] = group;
             });
             self.SetStatus(""); self.Changed();
         })}});

}
void SchemaEditor::RemoveGroup(int row) {
    const auto& groups = m_document.Schema().groups;
    if (row < 0 || static_cast<std::size_t>(row) >= groups.size()) return;
    const auto id = groups[static_cast<std::size_t>(row)].id;
    ae::ShowDialog("Remove group?", Label("Remove " + id + "? Its feature channels will remain."),
        {{"Cancel", false, {}}, {"Remove", true, Guard(weak_from_this(), [id](SchemaEditor& self) {
            self.m_document.Edit([&](PoseSchema& p) {
                std::erase_if(p.groups, [&](const ChannelGroup& g) { return g.id == id; });
            });
            self.Changed();
        })}});
}
int SchemaEditor::SelectedRow(bool group) const {
    const auto rows = (group ? m_groups : m_channels).Selection();
    const auto count = group ? m_document.Schema().groups.size() : m_document.Schema().channels.size();
    return rows.size() == 1U && rows.front() >= 0 && static_cast<std::size_t>(rows.front()) < count ? rows.front() : -1;
}
void SchemaEditor::RefreshActions() {
    const bool channel = SelectedRow(false) >= 0, group = SelectedRow(true) >= 0;
    m_channelEdit.Enabled(channel); m_channelRemove.Enabled(channel);
    m_groupEdit.Enabled(group); m_groupRemove.Enabled(group);
}
void SchemaEditor::Refresh() {
    if (m_shownRevision == m_revision) return;
    m_shownRevision = m_revision;
    const auto& p = m_document.Schema();
    m_channels.Rows(static_cast<int>(p.channels.size())).Refresh();
    m_groups.Rows(static_cast<int>(p.groups.size())).Refresh();
    m_channelEmpty.Visible(p.channels.empty()); m_groupEmpty.Visible(p.groups.empty());
    const auto& v = m_document.Validation();
    const std::string summary = std::to_string(p.channels.size()) + (p.channels.size() == 1U ? " channel   " : " channels   ") +
                                std::to_string(p.groups.size()) + (p.groups.size() == 1U ? " group   " : " groups   ") + F(p.sampleRate) + " Hz   " + (m_document.IsDirty() ? "Unsaved" : "Saved");
    m_summary.Text(v.IsValid() ? summary : v.field + ": " + v.message).Color(v.IsValid() ? "dim" : "error")
        .Tooltip("Schema: " + p.id + "  |  Root: " + p.rootJoint);
    m_save.Enabled(m_document.IsDirty() && v.IsValid()); m_undo.Enabled(m_document.CanUndo()); m_redo.Enabled(m_document.CanRedo());
    RefreshActions();
}
void SchemaEditor::Frame(){Refresh();if(m_document.IsDirty()!=m_shownDirty){m_shownDirty=m_document.IsDirty();if(m_onDirty)m_onDirty(m_shownDirty);}}
void SchemaEditor::Changed(){SetStatus("");++m_revision;Refresh();if(m_document.IsDirty()!=m_shownDirty){m_shownDirty=m_document.IsDirty();if(m_onDirty)m_onDirty(m_shownDirty);}}
void SchemaEditor::SetStatus(const std::string& text,bool error){if(m_status)m_status.Text(text).Visible(!text.empty()).Tooltip(text).Color(error?"error":"dim");}
void SchemaEditor::Save(){const auto r=m_document.Save();Changed();if(!r.IsOk())SetStatus(r.message,true);}
std::vector<ae::MenuItem> SchemaEditor::Menus(){auto w=weak_from_this();return{ae::MenuItem::Submenu("File",{ae::MenuItem::Item("Save",Guard(w,[](SchemaEditor& s){s.Save();}),"Ctrl+S","save")}),ae::MenuItem::Submenu("Edit",{ae::MenuItem::Item("Undo",Guard(w,[](SchemaEditor& s){if(s.m_document.Undo())s.Changed();}),"Ctrl+Z","undo"),ae::MenuItem::Item("Redo",Guard(w,[](SchemaEditor& s){if(s.m_document.Redo())s.Changed();}),"Ctrl+Y","redo")})};}
void SchemaEditor::RequestClose(std::function<void()> closed){if(!Dirty()){if(closed)closed();return;}if(m_closeAsked)return;m_closeAsked=true;auto w=weak_from_this();ae::ShowDialog("Unsaved Schema",Label("Save changes before closing?"),{{"Cancel",false,Guard(w,[](SchemaEditor& s){s.m_closeAsked=false;})},{"Discard",true,Guard(w,[closed](SchemaEditor& s){s.m_closeAsked=false;if(closed)closed();})},{"Save",true,Guard(w,[closed](SchemaEditor& s){s.m_closeAsked=false;s.Save();if(!s.Dirty()&&closed)closed();})}});}
bool OpenSchemaInWindow(const std::string& path){if(auto i=Windows().find(path);i!=Windows().end()){i->second.window.Focus();return true;}Closed().clear();auto e=std::make_shared<SchemaEditor>(path);if(!e->Start()){ae::Plugin::Log(AE_LOG_ERROR,"PoseDrive",e->Error());return false;}ae::WindowSpec s;s.title="Pose Schema - "+PathToUtf8(PathFromUtf8(path).filename());s.tabName=PathToUtf8(PathFromUtf8(path).stem());s.icon="pose_database";s.width=1180;s.height=760;s.body=e->Body(false);s.toolbar=e->Toolbar();s.menus=e->Menus();std::weak_ptr<SchemaEditor>w=e;s.onFrame=[w]{if(auto p=w.lock())p->Frame();};s.onCloseRequested=[w,path]{if(auto p=w.lock())p->RequestClose([path]{Close(path);});};auto window=ae::Window::Open(std::move(s));if(!window)return false;e->OnDirtyChanged([w,path](bool dirty){if(w.lock()){auto i=Windows().find(path);if(i!=Windows().end())i->second.window.SetDirty(dirty);}});Windows()[path]={std::move(e),window};window.Focus();return true;}
void ShutdownSchemaEditor(){for(auto& [path,w]:Windows())w.window.Close();Windows().clear();Closed().clear();}
} // namespace AE::PoseDrive
