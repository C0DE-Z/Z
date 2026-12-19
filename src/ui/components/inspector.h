#ifndef INSPECTOR_H
#define INSPECTOR_H

#include <QWidget>
#include <QVBoxLayout>
#include <QScrollArea>
#include <vector>
#include <functional>
#include "engine/pluginmanager.h"

class Inspector : public QWidget {
    Q_OBJECT
public:
    explicit Inspector(QWidget* parent = nullptr);

    // UI events carry the effect instance key, never the human-readable label.
    void loadEffect(const QString& effectId, const std::vector<ShaderParameter>& parameters, double currentTime,
                    const QString& displayName = {});
    void clearInspector();
    bool hasEffect() const { return !activeEffectId.isEmpty(); }
    void setCurrentTime(double currentTime);
    void updateParameterValue(const QString& paramName, double value);
    void syncParameters(const std::vector<ShaderParameter>& parameters);
    static int keyIndexAt(const AnimationCurve& curve, double time);

signals:
    void parameterEditStarted(const QString& effectId, const QString& paramName);
    void parameterChanged(const QString& effectId, const QString& paramName, double value);
    void keyframeRequested(const QString& effectId, const QString& paramName, double time, double value);
    void keyframeRemoveRequested(const QString& effectId, const QString& paramName, double time);
    void keyframeInterpolationRequested(const QString& effectId, const QString& paramName, double time, int mode);
    void parameterSelected(const QString& effectId, const QString& paramName);
    void removeEffectRequested(const QString& effectId);
    void scrubRequested(double time);
    void browseRequested();
    void stackRequested();

private:
    void resetContents();
    QString activeEffectId;
    QString effectTitle;
    double currentPlayheadTime = 0.0;
    std::vector<ShaderParameter> currentParameters;

    QVBoxLayout* mainLayout = nullptr;
    QScrollArea* scrollArea = nullptr;
    QWidget* scrollWidget = nullptr;
    QVBoxLayout* scrollLayout = nullptr;

    std::vector<std::function<void(double, bool)>> timeUpdateCallbacks;
};

#endif
