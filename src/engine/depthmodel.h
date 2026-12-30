#pragma once

#include "engine/videoframe.h"

#include <QString>
#include <QStringList>

#include <memory>
#include <vector>

// runs a monocular depth network on one picture at a time. everything stays on
// this machine
class DepthModel {
public:
    enum class Backend { Automatic, Gpu, Cpu };

    struct Raw {
        int width = 0, height = 0;
        std::vector<float> values; // top row first, larger is nearer
    };

    DepthModel();
    ~DepthModel();
    // what this build can run on
    static QStringList backends();

    bool load(const QString& path, Backend backend, QString* error);
    bool loaded() const { return bool(impl); }
    // "DirectML", "CPU"
    QString device() const { return where; }
    // `detail` is the length of the short side the network sees
    bool infer(const DecodedVideoFrame& frame, int detail, Raw& out, QString* error);

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
    QString where;
};
