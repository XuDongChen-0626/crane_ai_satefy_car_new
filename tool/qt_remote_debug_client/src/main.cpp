#include <QApplication>

#include "mainwindow.h"

int main(int argc, char *argv[])
{
    QApplication app(argc, argv);
    app.setApplicationName(QStringLiteral("Craner Remote Debug Client"));
    app.setOrganizationName(QStringLiteral("Craner"));

    MainWindow window;
    window.show();
    return app.exec();
}
