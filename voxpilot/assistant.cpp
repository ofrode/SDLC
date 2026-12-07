#include "assistant.h"
#include <QtWidgets>
#include <QtConcurrent>
#include <QtSql>
#include <optional>

struct Result {
    bool ok;
    QString text;
};

Result runTool(const QString &name, const QStringList &args, QByteArray *output,
               const QByteArray &input = {}, int timeout = 10000)
{
    QProcess process;
    process.start(name, args);
    if (!process.waitForStarted())
        return {false, "Не удалось запустить " + name};
    process.write(input);
    process.closeWriteChannel();
    if (!process.waitForFinished(timeout)) {
        process.kill();
        process.waitForFinished();
        return {false, "Истекло время работы " + name};
    }
    if (process.exitStatus() != QProcess::NormalExit || process.exitCode() != 0)
        return {false, "Ошибка " + name + ". Проверьте устройство и параметры."};
    *output = process.readAllStandardOutput();
    return {true, {}};
}

Result recognize(const QString &model)
{
    QByteArray audio, text;
    auto captured = runTool("arecord", {"-q", "-d", "4", "-t", "wav", "-f",
                            "S16_LE", "-r", "16000", "-c", "1", "-"}, &audio);
    if (!captured.ok)
        return captured;
    auto decoded = runTool("whisper-cli", {"-m", model, "-l", "auto", "-nt", "-np",
                           "-otxt", "-of", "-", "-f", "-"}, &text, audio, 90000);
    if (!decoded.ok)
        return decoded;
    auto phrase = QString::fromUtf8(text).simplified();
    if (phrase.isEmpty())
        return {false, "Речь не распознана."};
    return {true, phrase};
}

enum class Action { Louder, Quieter, Mute, Unmute };

std::optional<Action> resolve(QString phrase)
{
    phrase = phrase.simplified().toLower();
    phrase.remove(QRegularExpression("[.!?]+$"));
    static const QMap<QString, Action> catalog{
        {"громче", Action::Louder}, {"тише", Action::Quieter},
        {"без звука", Action::Mute}, {"включи звук", Action::Unmute},
        {"volume up", Action::Louder}, {"volume down", Action::Quieter},
        {"mute", Action::Mute}, {"unmute", Action::Unmute}
    };
    auto it = catalog.constFind(phrase);
    if (it == catalog.cend())
        return std::nullopt;
    return *it;
}

Result execute(Action action)
{
    const QString sink = "@DEFAULT_AUDIO_SINK@";
    QStringList args;
    switch (action) {
    case Action::Louder: args = {"set-volume", "-l", "1.0", sink, "5%+"}; break;
    case Action::Quieter: args = {"set-volume", sink, "5%-"}; break;
    case Action::Mute: args = {"set-mute", sink, "1"}; break;
    case Action::Unmute: args = {"set-mute", sink, "0"}; break;
    }
    QByteArray output;
    auto result = runTool("wpctl", args, &output);
    if (!result.ok)
        return result;
    result = runTool("wpctl", {"get-volume", sink}, &output);
    if (!result.ok)
        return {false, "Команда применена. Не удалось прочитать текущую громкость."};
    return {true, QString::fromUtf8(output).trimmed()};
}

bool openHistory()
{
    auto path = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    if (!QDir().mkpath(path))
        return false;
    auto db = QSqlDatabase::addDatabase("QSQLITE");
    db.setDatabaseName(path + "/history.sqlite");
    return db.open() && QSqlQuery().exec("CREATE TABLE IF NOT EXISTS history "
        "(time TEXT NOT NULL, phrase TEXT, outcome TEXT NOT NULL)");
}

int runVoxPilot(QApplication &app)
{
    app.setApplicationName("VoxPilot");
    QCommandLineParser parser;
    parser.setApplicationDescription("VoxPilot — локальное голосовое управление громкостью");
    parser.addHelpOption();
    parser.addPositionalArgument("model", "Путь к многоязычной модели whisper.cpp");
    parser.process(app);
    const auto paths = parser.positionalArguments();
    if (paths.size() != 1 || !QFileInfo(paths.first()).isFile())
        parser.showHelp(2);
    const auto model = QFileInfo(paths.first()).absoluteFilePath();
    const bool historyReady = openHistory();

    QWidget window;
    window.setWindowTitle("VoxPilot");
    auto *layout = new QVBoxLayout(&window);
    auto *status = new QLabel("Произнесите «громче», «тише», «без звука» или «включи звук».");
    status->setTextFormat(Qt::PlainText);
    status->setWordWrap(true);
    layout->addWidget(status);
    auto *listen = new QPushButton("Слушать 4 секунды (F8)");
    listen->setShortcut(QKeySequence(Qt::Key_F8));
    layout->addWidget(listen);

    auto finish = [&](const QString &phrase, QString outcome) {
        QSqlQuery query;
        query.prepare("INSERT INTO history VALUES (?, ?, ?)");
        query.addBindValue(QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs));
        // Store only catalogued phrases. Free speech may contain secrets.
        query.addBindValue(resolve(phrase) ? phrase : QString());
        query.addBindValue(outcome);
        if (!historyReady || !query.exec())
            outcome += " История недоступна.";
        status->setText(outcome);
        listen->setEnabled(true);
    };

    QObject::connect(listen, &QPushButton::clicked, &window, [&] {
        listen->setEnabled(false);
        status->setText("Слушаю 4 секунды. Затем начнётся локальное распознавание…");
        auto *speech = new QFutureWatcher<Result>(&window);
        QObject::connect(speech, &QFutureWatcher<Result>::finished, &window, [&, speech] {
            auto result = speech->result();
            speech->deleteLater();
            if (!result.ok) {
                finish({}, result.text);
                return;
            }
            const auto phrase = result.text;
            QMessageBox box(QMessageBox::Question, "Проверка фразы",
                "Уверенность не установлена. Команда ожидает подтверждения.\n\n" + phrase,
                QMessageBox::NoButton, &window);
            box.setTextFormat(Qt::PlainText);
            auto *confirm = box.addButton("Подтвердить", QMessageBox::AcceptRole);
            auto *repeat = box.addButton("Повторить", QMessageBox::ActionRole);
            auto *cancel = box.addButton("Отменить", QMessageBox::RejectRole);
            box.setDefaultButton(cancel);
            box.setEscapeButton(cancel);
            QDeadlineTimer deadline(15000, Qt::PreciseTimer);
            QTimer::singleShot(15000, Qt::PreciseTimer, &box, &QDialog::reject);
            box.exec();
            if (deadline.hasExpired()) {
                finish(phrase, "Время подтверждения истекло.");
            } else if (box.clickedButton() == repeat) {
                finish(phrase, "Запрошен повтор.");
                listen->click();
            } else if (box.clickedButton() != confirm) {
                finish(phrase, "Команда отменена.");
            } else if (auto action = resolve(phrase)) {
                status->setText("Применяю команду…");
                auto *work = new QFutureWatcher<Result>(&window);
                QObject::connect(work, &QFutureWatcher<Result>::finished, &window, [&, work, phrase] {
                    finish(phrase, work->result().text);
                    work->deleteLater();
                });
                work->setFuture(QtConcurrent::run(execute, *action));
            } else {
                finish({}, "Команда отсутствует в разрешённом каталоге.");
            }
        });
        speech->setFuture(QtConcurrent::run(recognize, model));
    });
    window.resize(480, 150);
    window.show();
    return app.exec();
}
