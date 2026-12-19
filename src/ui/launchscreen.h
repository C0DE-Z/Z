#ifndef LAUNCHSCREEN_H
#define LAUNCHSCREEN_H

#include <QSplashScreen>
#include <QString>
#include <functional>

namespace StartupProgress {
QString displayVersion();
void setReporter(std::function<void(const QString& status, int percent)> reporter);
void report(const QString& status, int percent);
} // namespace StartupProgress

class LaunchScreen : public QSplashScreen {
public:
    LaunchScreen(const QString& version, bool developerBuild);
    void setStatus(const QString& status, int percent);

protected:
    void drawContents(QPainter* painter) override;

private:
    QString m_status;
    int m_percent = 0;
};

#endif // LAUNCHSCREEN_H
