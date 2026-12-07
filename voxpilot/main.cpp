#include "assistant.h"
#include <QApplication>

int main(int argc, char **argv)
{
    QApplication app(argc, argv);
    return runVoxPilot(app);
}
