#ifndef PREMIERE_H
#define PREMIERE_H

// adobe premiere pro projects (.prproj): gzipped xml, a flat table of objects
// that point at each other with ObjectRef / ObjectURef. every time is in ticks

#include "core/project.h"

#include <QByteArray>
#include <QString>
#include <QStringList>

#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace Premiere {

inline constexpr long long kTicksPerSecond = 254016000000LL;

struct SequenceInfo {
    QString id;
    QString name;
    double duration = 0.0; // seconds, the end of the last clip
    int clips = 0;
    int width = 0;
    int height = 0;
    double fps = 0.0;
};

struct ImportOptions {
    // whether z has a video transition with this plugin id. unset takes every id
    std::function<bool(const std::string&)> hasTransition;
};

struct Sequence {
    QString name;
    SequenceSettings settings;
    std::vector<TimelineTrack> tracks;
    std::vector<MediaItem> media;
    std::vector<TimelineMarker> markers;
    // one line for each kind of thing that didnt make it across
    QStringList notes;
    int clips = 0;
};

class ProjectFile {
public:
    ProjectFile();
    ~ProjectFile();
    ProjectFile(const ProjectFile&) = delete;
    ProjectFile& operator=(const ProjectFile&) = delete;

    bool open(const QString& path, QString* error = nullptr);
    // gzipped or plain xml. `folder` resolves media paths stored relative to the project
    bool read(const QByteArray& data, const QString& folder, QString* error = nullptr);

    // the project format number (45 for premiere pro 26.3), 0 when unknown
    int version() const;
    // in the order the project lists them
    std::vector<SequenceInfo> sequences() const;
    // false when no sequence has that id
    bool importSequence(const QString& id, Sequence& out, const ImportOptions& options = {}) const;

private:
    struct Data;
    std::unique_ptr<Data> d;
};

inline bool isProjectPath(const QString& path) {
    return path.endsWith(QStringLiteral(".prproj"), Qt::CaseInsensitive);
}

} // namespace Premiere

#endif // PREMIERE_H
