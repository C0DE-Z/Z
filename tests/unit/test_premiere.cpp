#include "core/premiere.h"
#include "core/labels.h"
#include "test_checks.h"

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QTemporaryDir>

#include <cmath>
#include <cstdio>
#include <map>
#include <set>
#include <string>

using ZTest::check;

namespace {

QString sample(const char* name) {
    return QStringLiteral(Z_PREMIERE_SAMPLES "/") + QString::fromLatin1(name);
}

bool near(double a, double b, double tolerance = 1e-3) {
    return std::abs(a - b) <= tolerance;
}

Premiere::Sequence importFirst(const char* file, const char* sequenceName = nullptr,
                               const Premiere::ImportOptions& options = {}) {
    Premiere::ProjectFile project;
    QString error;
    Z_REQUIRE(project.open(sample(file), &error));
    for (const auto& info : project.sequences()) {
        if (sequenceName && info.name != QLatin1String(sequenceName)) continue;
        Premiere::Sequence out;
        Z_REQUIRE(project.importSequence(info.id, out, options));
        return out;
    }
    ZTest::fail("sequence not found", __FILE__, __LINE__);
}

const ProjectClip* clipNamed(const Premiere::Sequence& sequence, const char* name, TimelineTrackType type) {
    for (const auto& track : sequence.tracks) {
        if (track.type != type) continue;
        for (const auto& clip : track.clips) {
            if (clip.name == name) return &clip;
        }
    }
    return nullptr;
}

int clipCount(const Premiere::Sequence& sequence) {
    int count = 0;
    for (const auto& track : sequence.tracks) count += static_cast<int>(track.clips.size());
    return count;
}

bool notesMention(const Premiere::Sequence& sequence, const char* text) {
    for (const QString& note : sequence.notes) {
        if (note.contains(QLatin1String(text))) return true;
    }
    return false;
}

void testEveryVersionOpens() {
    struct Expected {
        const char* file;
        int version;
        int sequences;
        const char* firstName;
    };
    const Expected expected[] = {
        {"v18_pro2.prproj", 18, 1, "item 3"},
        {"v35.prproj", 35, 1, "item 8"},
        {"v42_2024.prproj", 42, 1, "item 16"},
        {"v43_2025.prproj", 43, 1, "item 68"},
        {"v45_markers.prproj", 45, 2, "Seq A"},
    };
    for (const Expected& e : expected) {
        Premiere::ProjectFile project;
        QString error;
        const bool opened = project.open(sample(e.file), &error);
        const auto sequences = project.sequences();
        const std::string what = std::string(e.file) + " opens with its version and sequences";
        check(opened && project.version() == e.version && static_cast<int>(sequences.size()) == e.sequences &&
                  sequences.front().name == QLatin1String(e.firstName),
              what.c_str());
    }
}

void testSequenceSettings() {
    Premiere::ProjectFile project;
    Z_REQUIRE(project.open(sample("v42_2024.prproj")));
    const auto info = project.sequences().front();
    check(info.width == 3840 && info.height == 2160, "sequence frame size comes from the video track group");
    check(near(info.fps, 62500.0 / 2083.0, 1e-9), "frame rate is ticks per second over ticks per frame");
    check(info.clips == 24, "sequence list counts every clip");

    const auto v43 = importFirst("v43_2025.prproj");
    check(v43.settings.width == 1920 && v43.settings.height == 1080 && near(v43.settings.fps, 25.0, 1e-9),
          "imported sequence settings");
    int videoTracks = 0;
    int audioTracks = 0;
    for (const auto& track : v43.tracks) (track.type == TimelineTrackType::Video ? videoTracks : audioTracks)++;
    bool grouped = true;
    for (size_t i = 1; i < v43.tracks.size(); ++i) {
        grouped = grouped && !(v43.tracks[i - 1].type == TimelineTrackType::Audio && v43.tracks[i].type == TimelineTrackType::Video);
    }
    check(videoTracks == 4 && audioTracks == 3 && grouped, "tracks keep premiere's count, video before audio");
    check(v43.tracks.front().name == "Video 1" && v43.tracks.back().name == "Audio 3", "default track names");
}

void testClipTiming() {
    QElapsedTimer timer;
    timer.start();
    const auto sequence = importFirst("v43_2025.prproj");
    std::printf("info: read and imported the 1.2 MB project in %lld ms\n", static_cast<long long>(timer.elapsed()));
    for (const QString& note : sequence.notes) std::printf("info: note: %s\n", qPrintable(note));
    check(clipCount(sequence) == sequence.clips && sequence.clips == 85, "all 85 clips of the real project come across");
    const ProjectClip* first = clipNamed(sequence, "item 138", TimelineTrackType::Video);
    check(first && near(first->timelineStart, 0.0) && near(first->sourceDuration, 10.12) && near(first->sourceStart, 0.0),
          "a clip keeps its place, length and in-point");
    const ProjectClip* music = clipNamed(sequence, "item 67", TimelineTrackType::Audio);
    check(music && near(music->timelineStart, 10.12) && near(music->sourceStart, 0.84), "an audio clip keeps its in-point");
    const ProjectClip* still = clipNamed(sequence, "item 9", TimelineTrackType::Video);
    check(still && near(still->sourceStart, 0.0), "a picture starts at its own beginning, not premiere's hour offset");
    bool mediaKnown = !sequence.media.empty();
    for (const auto& track : sequence.tracks) {
        for (const auto& clip : track.clips) {
            if (!clip.generator.empty()) continue;
            bool found = false;
            for (const auto& item : sequence.media) found = found || (item.id == clip.mediaId && item.filePath == clip.filePath);
            mediaKnown = mediaKnown && found;
        }
    }
    check(mediaKnown, "every clip's media is in the project panel list");
    const MediaItem* jpeg = nullptr;
    for (const auto& item : sequence.media) {
        if (item.id == still->mediaId) jpeg = &item;
    }
    check(jpeg && jpeg->still && jpeg->width == 828 && jpeg->height == 1000, "pictures are marked as stills with their size");
}

void testScale() {
    // pictures in this project were sized to the frame in premiere: z's 100 percent
    const auto sequence = importFirst("v43_2025.prproj");
    for (const char* name : {"item 27", "item 28", "item 49"}) {
        const ProjectClip* clip = clipNamed(sequence, name, TimelineTrackType::Video);
        const std::string what = std::string(name) + " fits the frame";
        check(clip && near(clip->transform.values[ClipTransform::Scale], 100.0, 0.01), what.c_str());
    }
    // 1080p clips set to scale to the frame of a 4k sequence, and a 4k clip
    const auto uhd = importFirst("v42_2024.prproj");
    bool fitted = true;
    int videoClips = 0;
    for (const auto& track : uhd.tracks) {
        if (track.type != TimelineTrackType::Video) continue;
        for (const auto& clip : track.clips) {
            ++videoClips;
            fitted = fitted && near(clip.transform.values[ClipTransform::Scale], 100.0, 1e-6);
        }
    }
    check(videoClips == 12 && fitted, "scale to frame size and same-size clips import at 100 percent");
}

void testKeyframes() {
    const auto sequence = importFirst("v43_2025.prproj");
    const ProjectClip* clip = clipNamed(sequence, "item 138", TimelineTrackType::Video);
    Z_REQUIRE(clip);
    const auto& scale = clip->transform.curves[ClipTransform::Scale].getKeyframes();
    check(scale.size() == 2 && near(scale[0].time, 2204858880000.0 / 254016000000.0, 1e-6) && near(scale[0].value, 100.0) &&
              near(scale[1].value, 400.0, 0.01),
          "scale keys keep their media time and values");
    check(clip->transform.animated(ClipTransform::PositionX) && clip->transform.animated(ClipTransform::PositionY),
          "an animated position animates both axes");
    const auto& opacity = clip->transform.curves[ClipTransform::Opacity].getKeyframes();
    check(!opacity.empty() && near(opacity.front().time, 0.0) && near(opacity.front().value, 0.0), "opacity keys come across");
    check(near(clip->transform.at(ClipTransform::Scale, scale[1].time), 400.0, 0.01), "the curve reaches the last key");

    // the still is shown at 108 percent of its pixels, which fits the frame
    const ProjectClip* still = clipNamed(sequence, "item 9", TimelineTrackType::Video);
    Z_REQUIRE(still);
    const auto& stillScale = still->transform.curves[ClipTransform::Scale].getKeyframes();
    // its first key sits at premiere's hour mark, 0.04 s before the in-point
    check(!stillScale.empty() && near(stillScale.front().value, 500.0 / 1.08, 0.05) && near(stillScale.front().time, -0.04, 1e-6),
          "picture keys convert to z's fitted scale and to seconds from the in-point");
}

void testTransitions() {
    const auto sequence = importFirst("v43_2025.prproj");
    const ProjectClip* left = clipNamed(sequence, "item 7", TimelineTrackType::Video);
    const ProjectClip* right = clipNamed(sequence, "item 8", TimelineTrackType::Video);
    Z_REQUIRE(left && right);
    const ProjectTransition* dissolve = nullptr;
    for (const auto& track : sequence.tracks) {
        for (const auto& transition : track.transitions) {
            if (transition.leftClipId == left->id && transition.rightClipId == right->id) dissolve = &transition;
        }
    }
    check(dissolve && dissolve->pluginId == "cross_dissolve" && near(dissolve->duration, 1.0) && near(dissolve->cutTime, 47.7),
          "a cross dissolve between two clips keeps its length and off-centre position");

    const ProjectClip* faded = clipNamed(sequence, "item 143", TimelineTrackType::Video);
    Z_REQUIRE(faded);
    const auto& keys = faded->transform.curves[ClipTransform::Opacity].getKeyframes();
    check(keys.size() == 2 && near(keys[0].time, 63.84 - 56.52) && near(keys[0].value, 100.0) && near(keys[1].value, 0.0),
          "a dissolve with no clip after it fades the picture out");

    const ProjectClip* music = clipNamed(sequence, "item 67", TimelineTrackType::Audio);
    Z_REQUIRE(music);
    check(near(music->fadeIn, 2.8) && near(music->fadeOut, 4.0) && music->fadeInShape == FadeShape::EqualPower,
          "constant power transitions at clip ends become equal power fades");
}

void testLinks() {
    const auto sequence = importFirst("v42_2024.prproj");
    const ProjectClip* video = clipNamed(sequence, "item 4", TimelineTrackType::Video);
    const ProjectClip* audio = clipNamed(sequence, "item 4", TimelineTrackType::Audio);
    check(video && audio && !video->linkId.empty() && video->linkId == audio->linkId, "linked picture and sound share a link");
    std::map<std::string, int> members;
    for (const auto& track : sequence.tracks) {
        for (const auto& clip : track.clips) {
            if (!clip.linkId.empty()) ++members[clip.linkId];
        }
    }
    bool pairs = members.size() == 11;
    for (const auto& [id, count] : members) pairs = pairs && count == 2;
    check(pairs, "every premiere link becomes one z link");
    std::set<std::string> ids;
    bool unique = true;
    for (const auto& track : sequence.tracks) {
        for (const auto& clip : track.clips) unique = unique && ids.insert(clip.id).second;
    }
    check(unique, "clip ids are unique across tracks");
}

void testMarkers() {
    const auto sequence = importFirst("v45_markers.prproj", "Seq A");
    Z_REQUIRE(sequence.markers.size() == 4);
    const auto& comment = sequence.markers[0];
    check(comment.name == "comment" && comment.comment == "with end" && near(comment.time, 0.5) && near(comment.duration, 1.0),
          "a marker keeps its name, comment, time and length");
    check(sequence.markers[1].name == "chapter" && near(sequence.markers[1].time, 1.0) &&
              sequence.markers[1].color != sequence.markers[0].color,
          "chapter markers get their own colour");
    check(sequence.markers[2].comment.find("https://example.com") != std::string::npos, "a web link keeps its address");
}

void testNestedAndDisabled() {
    const auto nested = importFirst("v45_retime.prproj", "Seq B");
    check(clipCount(nested) == 0 && notesMention(nested, "Seq A"), "nested sequences are named in the notes");
    const auto disabled = importFirst("v45_disabled.prproj", "Seq A");
    const ProjectClip* picture = clipNamed(disabled, "red_64x36.bmp", TimelineTrackType::Video);
    const ProjectClip* tone = clipNamed(disabled, "tone_440_1s.wav", TimelineTrackType::Audio);
    check(picture && !picture->enabled && tone && tone->enabled, "disabled clips stay disabled");
    check(tone && near(tone->volume, 1.0, 1e-6), "a 0 dB level stays at unity");
}

void testOldProject() {
    const auto lumetri = importFirst("v42_2024.prproj");
    check(notesMention(lumetri, "Lumetri Color (8)"), "effects z cannot read are counted in the notes");
    // four black videos carrying stacks of circle effects
    const auto effects = importFirst("v35.prproj");
    int blacks = 0;
    for (const auto& track : effects.tracks) {
        for (const auto& clip : track.clips) {
            if (clip.generator == "color" && clip.generatorSettings.value("color").toString() == "#000000") ++blacks;
        }
    }
    check(blacks == 4 && notesMention(effects, "Circle (32)") && notesMention(effects, "Gaussian Blur (8)"),
          "premiere pro 2017: black video comes across and its effects are listed");
    const auto sequence = importFirst("v18_pro2.prproj");
    check(clipCount(sequence) == 3 && notesMention(sequence, "Titles"), "premiere pro 2.0: clips import and the title is listed");
    check(near(sequence.settings.fps, 30000.0 / 1001.0, 1e-6) && sequence.settings.width == 480, "premiere pro 2.0 sequence settings");
}

void testRelativeMedia() {
    QTemporaryDir root;
    Z_REQUIRE(root.isValid());
    Z_REQUIRE(QDir(root.path()).mkpath(QStringLiteral("models/project")) && QDir(root.path()).mkpath(QStringLiteral("models/assets")));
    const QString projectPath = root.filePath(QStringLiteral("models/project/markers.prproj"));
    Z_REQUIRE(QFile::copy(sample("v45_markers.prproj"), projectPath));
    QFile picture(root.filePath(QStringLiteral("models/assets/red_64x36.bmp")));
    Z_REQUIRE(picture.open(QIODevice::WriteOnly) && picture.write("BM") == 2);
    picture.close();
    Premiere::ProjectFile project;
    Z_REQUIRE(project.open(projectPath));
    Premiere::Sequence sequence;
    Z_REQUIRE(project.importSequence(project.sequences().front().id, sequence));
    const ProjectClip* clip = clipNamed(sequence, "red_64x36.bmp", TimelineTrackType::Video);
    check(clip && QFileInfo(QString::fromStdString(clip->filePath)) == QFileInfo(picture.fileName()),
          "moved media is found next to the project");
    const ProjectClip* tone = clipNamed(sequence, "tone_440_1s.wav", TimelineTrackType::Audio);
    check(tone && QString::fromStdString(tone->filePath).endsWith(QLatin1String("tone_440_1s.wav")),
          "missing media keeps premiere's path for relinking");
}

void testDamagedFiles() {
    Premiere::ProjectFile project;
    QString error;
    check(!project.read(QByteArray("not a project"), {}, &error) && !error.isEmpty(), "plain garbage is refused with a reason");
    QFile file(sample("v45_markers.prproj"));
    Z_REQUIRE(file.open(QIODevice::ReadOnly));
    const QByteArray gzip = file.readAll();
    error.clear();
    check(!project.read(gzip.left(gzip.size() / 2), {}, &error) && !error.isEmpty(), "a cut short file is refused");
    error.clear();
    check(!project.read(QByteArray("<?xml version=\"1.0\"?><FinalCutProject/>"), {}, &error) && !error.isEmpty(),
          "xml that is not premiere is refused");
    check(project.read(QByteArray("<PremiereData Version=\"3\"/>"), {}) && project.sequences().empty(),
          "an empty project has no sequences");
    check(project.read(gzip, {}) && project.sequences().size() == 2, "a failed read leaves the reader usable");
}

// what the sample projects dont have: generators, speed, blend modes, effects,
// volume keys, a link and a transition z doesnt have
const char* kSynthetic = R"(<?xml version="1.0" encoding="UTF-8"?>
<PremiereData Version="3">
 <Project ObjectID="1" Version="45"/>
 <Sequence ObjectUID="seq" Version="12">
  <Name>Synthetic</Name>
  <PersistentGroupContainer><LinkContainer><Links><Link Index="0" ObjectRef="90"/></Links></LinkContainer></PersistentGroupContainer>
  <TrackGroups>
   <TrackGroup Index="0"><Second ObjectRef="10"/></TrackGroup>
   <TrackGroup Index="1"><Second ObjectRef="11"/></TrackGroup>
  </TrackGroups>
 </Sequence>
 <VideoTrackGroup ObjectID="10"><TrackGroup><Tracks><Track Index="0" ObjectURef="vt"/></Tracks><FrameRate>10160640000</FrameRate></TrackGroup><FrameRect>0,0,1920,1080</FrameRect></VideoTrackGroup>
 <AudioTrackGroup ObjectID="11"><TrackGroup><Tracks><Track Index="0" ObjectURef="at"/></Tracks></TrackGroup></AudioTrackGroup>
 <VideoClipTrack ObjectUID="vt"><ClipTrack>
  <Track><IsLocked>true</IsLocked><Index>0</Index><ID>1</ID></Track>
  <ClipItems><TrackItems>
   <TrackItem Index="0" ObjectRef="20"/><TrackItem Index="1" ObjectRef="21"/><TrackItem Index="2" ObjectRef="22"/><TrackItem Index="3" ObjectRef="23"/>
  </TrackItems></ClipItems>
  <TransitionItems><TrackItems><TrackItem Index="0" ObjectRef="25"/></TrackItems></TransitionItems>
 </ClipTrack></VideoClipTrack>
 <AudioClipTrack ObjectUID="at"><ClipTrack>
  <Track><IsMuted>true</IsMuted><Index>0</Index><ID>2</ID></Track>
  <ClipItems><TrackItems><TrackItem Index="0" ObjectRef="24"/></TrackItems></ClipItems>
 </ClipTrack></AudioClipTrack>

 <VideoClipTrackItem ObjectID="20"><ClipTrackItem><TrackItem><End>508032000000</End></TrackItem><SubClip ObjectRef="30"/></ClipTrackItem></VideoClipTrackItem>
 <SubClip ObjectID="30"><Clip ObjectRef="40"/><Name>Black Video</Name></SubClip>
 <VideoClip ObjectID="40"><Clip><Source ObjectRef="50"/><InPoint>914457600000000</InPoint></Clip></VideoClip>
 <VideoMediaSource ObjectID="50"><MediaSource><Media ObjectURef="m-black"/></MediaSource></VideoMediaSource>
 <Media ObjectUID="m-black"><VideoStream ObjectRef="60"/><FilePath>1112293707</FilePath><Title>Black Video</Title></Media>
 <VideoStream ObjectID="60"><FrameRect>0,0,1920,1080</FrameRect><IsStill>true</IsStill></VideoStream>

 <VideoClipTrackItem ObjectID="21"><ClipTrackItem>
  <ComponentOwner><Components ObjectRef="70"/></ComponentOwner>
  <TrackItem><Start>508032000000</Start><End>1016064000000</End></TrackItem><SubClip ObjectRef="31"/>
 </ClipTrackItem></VideoClipTrackItem>
 <SubClip ObjectID="31"><Clip ObjectRef="41"/><Name>Shot</Name></SubClip>
 <VideoClip ObjectID="41"><Clip><Source ObjectRef="51"/><InPoint>254016000000</InPoint><PlaybackSpeed>2</PlaybackSpeed><PlayBackwards>true</PlayBackwards>
  <Node><Properties><asl.clip.label.name>BE.Prefs.LabelColors.7</asl.clip.label.name></Properties></Node></Clip></VideoClip>
 <VideoMediaSource ObjectID="51"><MediaSource><Media ObjectURef="m-shot"/></MediaSource></VideoMediaSource>
 <Media ObjectUID="m-shot"><VideoStream ObjectRef="61"/><AudioStream ObjectRef="62"/><FilePath>C:\media\shot.mov</FilePath><Title>shot.mov</Title></Media>
 <VideoStream ObjectID="61"><FrameRect>0,0,3840,2160</FrameRect><FrameRate>10160640000</FrameRate><Duration>2540160000000</Duration></VideoStream>
 <AudioStream ObjectID="62"><Duration>2540160000000</Duration></AudioStream>
 <VideoComponentChain ObjectID="70"><ComponentChain><Components>
  <Component Index="0" ObjectRef="71"/><Component Index="1" ObjectRef="72"/><Component Index="2" ObjectRef="73"/><Component Index="3" ObjectRef="79"/>
 </Components></ComponentChain></VideoComponentChain>
 <VideoFilterComponent ObjectID="71"><Component><Params>
  <Param Index="0" ObjectRef="100"/><Param Index="1" ObjectRef="101"/><Param Index="2" ObjectRef="102"/>
 </Params><DisplayName>Opacity</DisplayName></Component><MatchName>AE.ADBE Opacity</MatchName></VideoFilterComponent>
 <VideoComponentParam ObjectID="100"><StartKeyframe>-91445760000000000,80.,0,0,0,0,0,0</StartKeyframe><ParameterID>1</ParameterID></VideoComponentParam>
 <VideoComponentParam ObjectID="101"><StartKeyframe>-91445760000000000,24,0,0,0,0,0,0</StartKeyframe><ParameterID>2</ParameterID></VideoComponentParam>
 <VideoComponentParam ObjectID="102"><StartKeyframe>-91445760000000000,18,0,0,0,0,0,0</StartKeyframe><ParameterID>3</ParameterID></VideoComponentParam>
 <VideoFilterComponent ObjectID="72"><Component><Params>
  <Param Index="0" ObjectRef="110"/><Param Index="1" ObjectRef="111"/><Param Index="2" ObjectRef="112"/>
 </Params><DisplayName>Motion</DisplayName></Component><MatchName>AE.ADBE Motion</MatchName></VideoFilterComponent>
 <PointComponentParam ObjectID="110"><StartKeyframe>-91445760000000000,0.5:0.5,0,0,0,0,0,0,5,4,0,0,0,0</StartKeyframe>
  <Keyframes>254016000000,0.25:0.5,4,0,0,0.16666666666666666,0,0.16666666666666666,5,4,0,0,0,0;381024000000,0.75:0.5,0,0,0,0.16666666666666666,0,0.16666666666666666,5,4,0,0,0,0;</Keyframes><ParameterID>1</ParameterID></PointComponentParam>
 <VideoComponentParam ObjectID="111"><StartKeyframe>-91445760000000000,50.,0,0,0,0,0,0</StartKeyframe><CurrentValue>50</CurrentValue>
  <Keyframes>254016000000,50.,5,0,0,0.16666666666666666,20,0.16666666666666666;508032000000,60.,5,0,-10,0.16666666666666666,0,0.16666666666666666;</Keyframes><ParameterID>2</ParameterID></VideoComponentParam>
 <VideoComponentParam ObjectID="112"><StartKeyframe>-91445760000000000,10.,0,0,0,0,0,0</StartKeyframe><ParameterID>8</ParameterID></VideoComponentParam>
 <VideoFilterComponent ObjectID="73"><Component><Params/><DisplayName>Gaussian Blur</DisplayName></Component><MatchName>AE.ADBE Gaussian Blur 2</MatchName></VideoFilterComponent>
 <VideoFilterComponent ObjectID="79"><Component><Params/><DisplayName>Mosaic</DisplayName><Bypass>true</Bypass></Component><MatchName>AE.ADBE Mosaic</MatchName></VideoFilterComponent>

 <VideoClipTrackItem ObjectID="22"><ClipTrackItem><TrackItem><Start>1016064000000</Start><End>1524096000000</End></TrackItem><SubClip ObjectRef="32"/></ClipTrackItem></VideoClipTrackItem>
 <SubClip ObjectID="32"><Clip ObjectRef="42"/><Name>Color Matte</Name></SubClip>
 <VideoClip ObjectID="42"><Clip><Source ObjectRef="52"/><InPoint>914457600000000</InPoint></Clip></VideoClip>
 <VideoMediaSource ObjectID="52"><MediaSource><Media ObjectURef="m-matte"/></MediaSource></VideoMediaSource>
 <Media ObjectUID="m-matte"><VideoStream ObjectRef="63"/><ImporterPrefs>/4AAAAEAAAA=</ImporterPrefs><FilePath>1129270354</FilePath><Title>Color Matte</Title></Media>
 <VideoStream ObjectID="63"><IsStill>true</IsStill></VideoStream>

 <VideoClipTrackItem ObjectID="23"><ClipTrackItem><TrackItem><Start>1524096000000</Start><End>1778112000000</End></TrackItem><SubClip ObjectRef="33"/></ClipTrackItem></VideoClipTrackItem>
 <SubClip ObjectID="33"><Clip ObjectRef="43"/><Name>Transparent Video</Name></SubClip>
 <VideoClip ObjectID="43"><Clip><Source ObjectRef="53"/></Clip></VideoClip>
 <VideoMediaSource ObjectID="53"><MediaSource><Media ObjectURef="m-clear"/></MediaSource></VideoMediaSource>
 <Media ObjectUID="m-clear"><FilePath>1414680150</FilePath><Title>Transparent Video</Title></Media>

 <VideoTransitionTrackItem ObjectID="25"><TransitionTrackItem>
  <TrackItem><Start>889056000000</Start><End>1143072000000</End></TrackItem>
  <DisplayName>Iris Round</DisplayName><Alignment>127008000000</Alignment>
  <HasOutgoingClip>true</HasOutgoingClip><HasIncomingClip>true</HasIncomingClip>
 </TransitionTrackItem></VideoTransitionTrackItem>

 <AudioClipTrackItem ObjectID="24"><ClipTrackItem>
  <ComponentOwner><Components ObjectRef="74"/></ComponentOwner>
  <TrackItem><End>508032000000</End></TrackItem><SubClip ObjectRef="34"/>
 </ClipTrackItem></AudioClipTrackItem>
 <SubClip ObjectID="34"><Clip ObjectRef="44"/><Name>Shot</Name></SubClip>
 <AudioClip ObjectID="44"><Clip><Source ObjectRef="54"/><InPoint>0</InPoint></Clip></AudioClip>
 <AudioMediaSource ObjectID="54"><MediaSource><Media ObjectURef="m-shot"/></MediaSource></AudioMediaSource>
 <AudioComponentChain ObjectID="74"><ComponentChain><Components><Component Index="0" ObjectRef="75"/></Components></ComponentChain></AudioComponentChain>
 <AudioFilterComponent ObjectID="75"><Component><Params>
  <Param Index="0" ObjectRef="120"/><Param Index="1" ObjectRef="121"/>
 </Params><DisplayName>Volume</DisplayName></Component><FilterMatchName>Internal Volume Stereo</FilterMatchName></AudioFilterComponent>
 <AudioComponentParam ObjectID="120"><IsTimeVarying>false</IsTimeVarying></AudioComponentParam>
 <AudioComponentParam ObjectID="121"><StartKeyframe>-91445760000000000,0.177827939391,0,0,0,0,0,0</StartKeyframe>
  <Keyframes>0,0.17782793939113617,0,0,0,0.16666666666666666,0,0.16666666666666666;254016000000,0.056234132519034911,0,0,0,0.16666666666666666,0,0.16666666666666666;</Keyframes></AudioComponentParam>

 <Link ObjectID="90"><TrackItemGroup><TrackItems><TrackItem Index="0" ObjectRef="21"/><TrackItem Index="1" ObjectRef="24"/></TrackItems></TrackItemGroup></Link>
</PremiereData>
)";

void testSynthetic() {
    Premiere::ProjectFile project;
    QString error;
    Z_REQUIRE(project.read(QByteArray(kSynthetic), QString(), &error));
    Premiere::ImportOptions options;
    options.hasTransition = [](const std::string& id) { return id != "iris"; };
    Premiere::Sequence sequence;
    Z_REQUIRE(project.importSequence(QStringLiteral("seq"), sequence, options));
    Z_REQUIRE(sequence.tracks.size() == 2);
    const TimelineTrack& video = sequence.tracks[0];
    const TimelineTrack& audio = sequence.tracks[1];
    check(video.locked && audio.muted, "track lock and mute come across");
    Z_REQUIRE(video.clips.size() == 3 && audio.clips.size() == 1);

    const ProjectClip& black = video.clips[0];
    check(black.generator == "color" && black.generatorSettings.value("color").toString() == "#000000" && near(black.sourceDuration, 2.0),
          "black video becomes a black color generator");
    const ProjectClip& matte = video.clips[2];
    check(matte.generator == "color" && matte.generatorSettings.value("color").toString() == "#FF8000",
          "a color matte keeps its colour");

    const ProjectClip& shot = video.clips[1];
    check(near(shot.sourceStart, 1.0) && near(shot.speed.speed, 2.0) && shot.speed.reverse && near(shot.sourceDuration, 2.0),
          "in-point, speed and reverse");
    check(near(shot.transform.values[ClipTransform::Opacity], 80.0) && shot.transform.blend == BlendMode::Normal,
          "opacity comes across, a blend mode z lacks falls back to normal");
    // a 4k picture in a 1080p sequence at premiere's 50 percent fills the frame: z's 100
    const auto& scale = shot.transform.curves[ClipTransform::Scale].getKeyframes();
    check(scale.size() == 2 && near(scale[0].value, 100.0) && near(scale[1].value, 120.0) && near(scale[0].time, 0.0) &&
              near(scale[1].time, 1.0) && scale[0].mode == InterpolationMode::Bezier && near(scale[0].handleOutY / scale[0].handleOutX, 40.0) &&
              near(scale[1].handleInY / std::abs(scale[1].handleInX), -20.0),
          "bezier scale keys keep their slopes, scaled to z's fit");
    const auto& positionX = shot.transform.curves[ClipTransform::PositionX].getKeyframes();
    check(positionX.size() == 2 && positionX[0].mode == InterpolationMode::Step && near(positionX[0].value, 0.25) &&
              near(positionX[1].value, 0.75) && near(shot.transform.at(ClipTransform::PositionX, 0.4), 0.25),
          "a hold key holds its value until the next one");
    check(shot.label == Labels::kPalette[7].hex, "the clip's label colour");

    const ProjectClip& sound = audio.clips[0];
    check(sound.gainKeys.size() == 2 && near(sound.gainKeys[0].gainDb, 0.0, 1e-6) && near(sound.gainKeys[1].gainDb, -10.0, 1e-4) &&
              near(sound.gainKeys[1].sourceTime, 1.0),
          "volume keyframes become gain keys in dB");
    check(!shot.linkId.empty() && shot.linkId == sound.linkId, "the link between picture and sound");
    check(sequence.media.size() == 1 && sequence.media[0].width == 3840 && sequence.media[0].hasAudio, "one media item for the shot");

    check(video.transitions.size() == 1 && video.transitions[0].pluginId == "cross_dissolve" &&
              video.transitions[0].leftClipId == shot.id && video.transitions[0].rightClipId == matte.id &&
              near(video.transitions[0].cutTime, 4.0),
          "a transition z lacks becomes a cross dissolve on the same cut");
    check(notesMention(sequence, "Iris Round") && notesMention(sequence, "Gaussian Blur") && !notesMention(sequence, "Mosaic") &&
              notesMention(sequence, "Vivid Light") && notesMention(sequence, "Crop") && notesMention(sequence, "Transparent Video") &&
              notesMention(sequence, "color matte"),
          "the notes list what did not come across");
}

} // namespace

int main() {
    testEveryVersionOpens();
    testSequenceSettings();
    testClipTiming();
    testScale();
    testKeyframes();
    testTransitions();
    testLinks();
    testMarkers();
    testNestedAndDisabled();
    testOldProject();
    testRelativeMedia();
    testDamagedFiles();
    testSynthetic();
    if (ZTest::failures) {
        std::printf("%d FAILURE(S)\n", ZTest::failures);
        return 1;
    }
    std::printf("all premiere import checks passed\n");
    return 0;
}
