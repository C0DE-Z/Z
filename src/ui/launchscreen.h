#ifndef LAUNCHSCREEN_H
#define LAUNCHSCREEN_H

#include <QSplashScreen>
#include <QString>
#include <functional>

// Startup progress shared by main() and MainWindow. Code that runs during
// startup calls StartupProgress::report(); the launch screen, when shown,
// displays it. With no reporter installed (tests, smoke runs) it does nothing.
namespace StartupProgress {
void setReporter(std::function<void(const QString& status, int percent)> reporter);
void report(const QString& status, int percent);
} // namespace StartupProgress

// Branded loading window shown while the editor starts.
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
