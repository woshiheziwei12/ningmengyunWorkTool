#pragma once
#include <QIcon>
#include <QFrame>
#include <QTableWidgetItem>

class QLabel;
class QPushButton;

namespace WorkspaceArt {
enum class Symbol {
    Home, Cloud, Subjects, Voucher, Folder, Search, Download, Upload, Repair, Restore,
    Trash, Calendar, Merge, Copy, Key, Hierarchy, Table, Database, Document,
    Code, Check, Number, Edit, Clean, Contacts, Link, Chevron, External, Refresh, Back,
    Mountain, Planet, Crown
};

Symbol categoryIcon(int category);
QPixmap glyph(Symbol symbol, const QColor &color, int size);
QLabel *symbolLabel(QWidget *parent, Symbol symbol, int size);
QString defaultStyleSheet();
void installThemeMenu(QWidget *window, QPushButton *button, bool production);

class Banner : public QFrame
{
public:
    explicit Banner(QWidget *parent);
protected:
    void paintEvent(QPaintEvent *event) override;
private:
    QString m_theme;
    QPixmap m_image;
};

// Resolve the foreground at paint time, including rows created before a theme switch.
class StatusItem : public QTableWidgetItem
{
public:
    using QTableWidgetItem::QTableWidgetItem;
    enum Tone { Success, Error, Muted, Progress };
    static constexpr int ToneRole = Qt::UserRole + 77;
    QVariant data(int role) const override;
};
}
