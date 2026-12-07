#include "../assistant.h"
#include <QtSql>
#include <QtWidgets>

int main(int argc, char **argv)
{
    QTemporaryDir directory;
    if (!directory.isValid() || !QDir::setCurrent(directory.path()))
        return 1;
    auto writeFile = [](const QString &name, const QByteArray &data) {
        QFile file(name);
        if (!file.open(QIODevice::WriteOnly) || file.write(data) != data.size())
            qFatal("Could not write fixture");
        file.setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
    };
    qputenv("XDG_DATA_HOME", directory.path().toUtf8());
    qputenv("PATH", directory.path().toUtf8() + ":" + qgetenv("PATH"));
    writeFile("arecord", "#!/bin/sh\nprintf audio");
    writeFile("whisper-cli", "#!/bin/sh\ntest \"$(cat)\" = audio && cat phrase");
    writeFile("wpctl", "#!/bin/sh\necho \"$*\" >> actions\necho 'Volume: 0.50'");
    QApplication app(argc, argv);
    int completed = 0;
    const QStringList choices{"Повторить", "Подтвердить", "Отменить", "Подтвердить", ""};
    const QStringList phrases{"громче", "тише", "без звука", "посторонний текст", "mute"};
    writeFile("phrase", phrases.first().toUtf8());
    QTimer driver;
    driver.setInterval(50);
    QObject::connect(&driver, &QTimer::timeout, [&] {
        auto *box = qobject_cast<QMessageBox *>(app.activeModalWidget());
        if (box && completed < choices.size()) {
            if (!box->text().endsWith(phrases[completed]))
                qFatal("Stale phrase in dialog");
            QString choice = choices[completed];
            if (choice.isEmpty()) {
                ++completed; // Let the real confirmation timeout expire.
                return;
            }
            for (auto *button : box->buttons()) {
                if (button->text() == choice) {
                    ++completed;
                    writeFile("phrase", phrases[completed].toUtf8());
                    button->click();
                    return;
                }
            }
        }
        if (box)
            return;
        for (auto *window : app.topLevelWidgets()) {
            auto *listen = window->findChild<QPushButton *>();
            if (!window->isVisible() || !listen || !listen->isEnabled())
                continue;
            if (completed < choices.size())
                listen->click();
            else
                app.quit();
            return;
        }
    });
    driver.start();
    runVoxPilot(app);
    QFile calls("actions");
    if (!calls.open(QIODevice::ReadOnly) || calls.readAll() !=
        "set-volume @DEFAULT_AUDIO_SINK@ 5%-\nget-volume @DEFAULT_AUDIO_SINK@\n")
        return 2;
    QSqlQuery history("SELECT outcome FROM history ORDER BY rowid");
    QStringList outcomes;
    while (history.next())
        outcomes << history.value(0).toString();
    return outcomes == QStringList{"Запрошен повтор.", "Volume: 0.50", "Команда отменена.",
        "Команда отсутствует в разрешённом каталоге.", "Время подтверждения истекло."} ? 0 : 3;
}
