#include <QApplication>

#include "mainwindow.h"

int main(int argc, char *argv[])
{
    QApplication app(argc, argv);
    app.setApplicationName("Craner OLog Client");
    app.setOrganizationName("Craner");

    MainWindow win;
    win.show();
    return app.exec();
}
