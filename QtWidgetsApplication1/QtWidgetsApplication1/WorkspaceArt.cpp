#include "WorkspaceArt.h"
#include <QActionGroup>
#include <QFile>
#include <QLabel>
#include <QMenu>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QSettings>
#include <QTableWidget>

namespace WorkspaceArt {
Symbol categoryIcon(int category)
{
    static const Symbol icons[] = {Symbol::Home, Symbol::Cloud, Symbol::Subjects,
        Symbol::Voucher, Symbol::Folder, Symbol::Search};
    return icons[qBound(0, category, 5)];
}

// A common 24-unit grid keeps navigation and tool pictograms aligned at any DPI.
static void drawSymbol(QPainter &p, Symbol symbol, const QColor &color)
{
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(QPen(color, 1.75, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    p.setBrush(Qt::NoBrush);
    auto line = [&](std::initializer_list<QPoint> points) {
        p.drawPolyline(points.begin(), int(points.size()));
    };
    auto box = [&](int x, int y, int w, int h) { p.drawRoundedRect(QRectF(x,y,w,h),1.8,1.8); };
    auto circle = [&](int x, int y, int r) { p.drawEllipse(QPointF(x,y),r,r); };
    QPainterPath path;
    switch (symbol) {
    case Symbol::Home:
        for (int x : {3,14}) for (int y : {3,14}) box(x,y,7,7);
        break;
    case Symbol::Cloud:
        path.moveTo(7,19); path.cubicTo(0,19,0,9,6,9);
        path.cubicTo(7,2,17,2,18,10); path.cubicTo(24,10,24,19,17,19);
        path.closeSubpath(); p.drawPath(path); break;
    case Symbol::Subjects:
        line({{12,2},{22,7},{12,12},{2,7},{12,2}});
        for (int y : {12,17}) line({{2,y},{12,y+5},{22,y}});
        break;
    case Symbol::Voucher:
        line({{4,21},{4,3},{20,3},{20,21},{16,18},{12,21},{8,18},{4,21}});
        p.drawLine(8,8,16,8); p.drawLine(8,13,13,13); break;
    case Symbol::Folder:
        line({{2,19},{2,5},{9,5},{12,8},{22,8},{22,19},{2,19}});
        p.drawLine(3,11,21,11); break;
    case Symbol::Search: circle(10,10,7); p.drawLine(15,15,21,21); break;
    case Symbol::Download: case Symbol::Upload:
        line({{3,15},{3,20},{21,20},{21,15}});
        p.drawLine(12,3,12,15);
        if (symbol == Symbol::Download) line({{7,10},{12,15},{17,10}});
        else line({{7,8},{12,3},{17,8}});
        break;
    case Symbol::Repair:
        path.moveTo(16,3); path.cubicTo(11,2,8,6,9,11); path.lineTo(3,17);
        path.cubicTo(0,20,4,24,7,21); path.lineTo(13,15);
        path.cubicTo(18,16,22,12,21,8); path.lineTo(17,11);
        path.lineTo(13,7); path.closeSubpath(); p.drawPath(path); break;
    case Symbol::Restore: case Symbol::Refresh:
        p.drawArc(QRectF(3,3,18,18),155*16,-310*16);
        line({{3,3},{3,9},{9,9}});
        if (symbol == Symbol::Restore) line({{12,7},{12,12},{16,14}});
        break;
    case Symbol::Trash:
        line({{5,6},{6,21},{18,21},{19,6}}); p.drawLine(3,6,21,6);
        p.drawLine(9,3,15,3); p.drawLine(10,10,10,17); p.drawLine(14,10,14,17); break;
    case Symbol::Calendar: case Symbol::Table:
        box(3,5,18,16); p.drawLine(3,10,21,10);
        if (symbol == Symbol::Calendar) {
            p.drawLine(8,3,8,7); p.drawLine(16,3,16,7); line({{9,15},{11,17},{15,13}});
        } else { p.drawLine(3,15,21,15); p.drawLine(10,10,10,21); }
        break;
    case Symbol::Merge:
        p.translate(24,24); p.rotate(180);
        line({{12,21},{12,14},{5,7},{5,3}}); line({{12,14},{19,7},{19,3}});
        line({{8,17},{12,21},{16,17}});
        break;
    case Symbol::Copy: box(9,9,12,12); line({{5,15},{3,15},{3,3},{15,3},{15,5}}); break;
    case Symbol::Key: circle(7,16,5); line({{11,12},{20,3},{22,5}}); p.drawLine(16,7,19,10); break;
    case Symbol::Hierarchy:
        box(9,2,6,6); box(2,16,6,6); box(16,16,6,6);
        line({{5,16},{5,12},{19,12},{19,16}}); p.drawLine(12,8,12,12); break;
    case Symbol::Database:
        p.drawEllipse(QRectF(4,2,16,6)); p.drawLine(4,5,4,18); p.drawLine(20,5,20,18);
        for (int y : {8,15}) p.drawArc(QRectF(4,y,16,6),180*16,180*16);
        break;
    case Symbol::Document: box(5,2,14,20); for (int y : {7,12,17}) p.drawLine(9,y,15,y); break;
    case Symbol::Code: line({{7,7},{2,12},{7,17}}); line({{17,7},{22,12},{17,17}}); p.drawLine(14,4,10,20); break;
    case Symbol::Check: circle(12,12,9); line({{8,12},{11,15},{16,9}}); break;
    case Symbol::Number:
        for (int n : {8,16}) { p.drawLine(n+2,3,n-2,21); p.drawLine(3,n,21,n); } break;
    case Symbol::Edit: line({{3,21},{4,16},{17,3},{21,7},{8,20},{3,21}}); p.drawLine(14,6,18,10); break;
    case Symbol::Clean: line({{3,14},{14,3},{21,10},{10,21},{3,14}}); p.drawLine(8,9,15,16); p.drawLine(10,21,21,21); break;
    case Symbol::Contacts:
        circle(9,8,4); p.drawArc(QRectF(2,14,14,13),0,180*16);
        p.drawArc(QRectF(12,4,7,8),-75*16,150*16); p.drawArc(QRectF(11,14,11,12),0,75*16); break;
    case Symbol::Link: circle(6,6,3); circle(18,18,3); line({{6,9},{6,18},{15,18}}); break;
    case Symbol::Chevron: line({{9,5},{16,12},{9,19}}); break;
    case Symbol::External: line({{9,5},{19,5},{19,15}}); p.drawLine(19,5,5,19); break;
    case Symbol::Back: line({{11,5},{4,12},{11,19}}); p.drawLine(4,12,21,12); break;
    case Symbol::Planet:
        circle(12,12,8); p.translate(12,12); p.rotate(-32); p.drawEllipse(QRectF(-12,-3,24,6)); break;
    case Symbol::Mountain:
        line({{2,19},{10,5},{18,19},{2,19}}); line({{14,12},{17,9},{22,19},{18,19}}); circle(18,5,2); break;
    case Symbol::Crown:
        line({{5,17},{2,6},{8,11},{12,4},{16,11},{22,6},{19,17},{5,17}}); p.drawLine(6,20,18,20); break;
    }
}

QPixmap glyph(Symbol symbol, const QColor &color, int size)
{
    QPixmap pix(size * 2, size * 2);
    pix.fill(Qt::transparent);
    pix.setDevicePixelRatio(2);
    QPainter p(&pix);
    p.scale(size / 24., size / 24.);
    drawSymbol(p, symbol, color);
    return pix;
}

class SymbolLabel final : public QLabel
{
public:
    SymbolLabel(QWidget *parent, Symbol symbol, int size) : QLabel(parent), m_symbol(symbol), m_size(size)
    {
        setFixedSize(size, size);
        setAttribute(Qt::WA_TransparentForMouseEvents);
    }
protected:
    void paintEvent(QPaintEvent *event) override
    {
        QLabel::paintEvent(event);
        QPainter p(this);
        p.translate((width() - m_size) / 2., (height() - m_size) / 2.);
        p.scale(m_size / 24., m_size / 24.);
        drawSymbol(p, m_symbol, palette().color(QPalette::WindowText));
    }
private:
    Symbol m_symbol;
    int m_size;
};

QLabel *symbolLabel(QWidget *parent, Symbol symbol, int size)
{
    return new SymbolLabel(parent, symbol, size);
}

enum Theme { Jade, Orbit, Rose };
struct ThemeInfo {
    const char *key;
    QString name;
    Symbol icon;
    const char *base;
    int radius;
};
static const ThemeInfo themes[] = {
    {"jade", QStringLiteral("仙侠"), Symbol::Mountain, "#103c40", 12},
    {"orbit", QStringLiteral("科幻"), Symbol::Planet, "#0c1537", 10},
    {"rose", QStringLiteral("少女公主"), Symbol::Crown, "#ffeaf1", 18}
};

Banner::Banner(QWidget *parent) : QFrame(parent)
{
    setObjectName("dashboardHero");
}

void Banner::paintEvent(QPaintEvent *)
{
    const int index = qBound(0, window()->property("workspaceTheme").toInt(), 2);
    const ThemeInfo &theme = themes[index];
    if (m_theme != theme.key) {
        m_theme = theme.key;
        m_image.load(":/Resource/Images/" + m_theme + ".png");
    }
    QPainter p(this);
    p.setRenderHints(QPainter::Antialiasing | QPainter::SmoothPixmapTransform);
    QPainterPath shape;
    shape.addRoundedRect(QRectF(rect()).adjusted(.5,.5,-.5,-.5), theme.radius, theme.radius);
    p.setClipPath(shape);
    QColor base(theme.base);
    p.fillRect(rect(), base);
    if (!m_image.isNull()) {
        // Preserve the full illustration height. Fade its quiet left edge into the copy area.
        const int h = qMax(height(), qMin(height() + 20, width() / 5));
        const int w = h * m_image.width() / m_image.height();
        const int x = width() - w;
        p.drawPixmap(x, (height() - h) / 2, w, h, m_image);
        const int fadeStart = qMax(x, int(width() * .46));
        QLinearGradient fade(fadeStart, 0, fadeStart + w * .32, 0);
        fade.setColorAt(0, base);
        base.setAlpha(0);
        fade.setColorAt(1, base);
        p.fillRect(rect(), fade);
    }
    p.setClipping(false);
    p.setPen(QPen(QColor(index == Rose ? "#efc5db" : index == Jade ? "#507066" : "#364e85")));
    p.drawPath(shape);
}

QVariant StatusItem::data(int role) const
{
    if (role == Qt::ForegroundRole && tableWidget()) {
        const QVariant tone = QTableWidgetItem::data(ToneRole);
        if (tone.isValid() && tone.toInt() >= Success && tone.toInt() <= Progress) {
            const bool light = tableWidget()->window()->property("workspaceTheme").toInt() == Rose;
            static const char *colors[][2] = {{"#6ee0b1","#087453"}, {"#ff91aa","#bd1f45"},
                {"#acbacd","#746579"}, {"#88ceff","#225eae"}};
            return QBrush(QColor(colors[tone.toInt()][light]));
        }
    }
    return QTableWidgetItem::data(role);
}

static QString styleSheet(int index, bool production)
{
    QFile file(":/Resource/qss/workspace.css");
    if (!file.open(QFile::ReadOnly)) return {};
    QString css = QString::fromUtf8(file.readAll());
    // Keep environment cues independent of the user's visual preference.
    struct Token { const char *name; const char *values[3]; };
    static const Token tokens[] = {
        //                       Jade       Orbit      Rose
        {"@canvas@",          {"#0d2028", "#0b1223", "#f6f5ff"}},
        {"@warmCanvas@",      {"#26201c", "#251d20", "#fff4ed"}},
        {"@shell@",           {"#112b31", "#111b31", "#fffaff"}},
        {"@panel@",           {"#163339", "#16233c", "#ffffff"}},
        {"@raised@",          {"#203f44", "#203053", "#f9eef7"}},
        {"@field@",           {"#10282f", "#0f1b33", "#fffaff"}},
        {"@line@",            {"#2b474a", "#283956", "#ecd9e8"}},
        {"@outline@",         {"#466466", "#405679", "#d7bbd3"}},
        {"@title@",           {"#fff4d8", "#f2f6ff", "#53294d"}},
        {"@copy@",            {"#deeee8", "#dce7fc", "#503c55"}},
        {"@muted@",           {"#acc7c2", "#abbad6", "#785e79"}},
        {"@quiet@",           {"#8ba9a5", "#899dbc", "#927c92"}},
        {"@accent@",          {"#f2d18e", "#7adcff", "#ac3879"}},
        {"@active@",          {"#284945", "#203b62", "#ffe2f0"}},
        {"@activeLine@",      {"#9e8657", "#386599", "#edb1d1"}},
        {"@primary@",         {"#147669", "#3462d4", "#b73776"}},
        {"@primaryHover@",    {"#178575", "#4573e2", "#ca4483"}},
        {"@pressed@",         {"#105c55", "#294ca8", "#9a2d64"}},
        {"@selection@",       {"#245f59", "#295480", "#93396d"}},
        {"@positive@",        {"#7be6ba", "#63e4bd", "#08775c"}},
        {"@negative@",        {"#ff98a9", "#ffa3b7", "#b22149"}},
        {"@dangerFill@",      {"#52343c", "#502b41", "#ffe4eb"}},
        {"@blue@",            {"#89d9e3", "#83c6ff", "#3d6bc5"}},
        {"@blueFill@",        {"#1b4952", "#203b66", "#e8f1ff"}},
        {"@violet@",          {"#c7bcfa", "#c4adff", "#8450bd"}},
        {"@violetFill@",      {"#393e58", "#362e60", "#f2e8ff"}},
        {"@gold@",            {"#f8d18d", "#ffc882", "#a85c1e"}},
        {"@goldFill@",        {"#4b4330", "#453747", "#fff0df"}},
        {"@green@",           {"#7ee2bf", "#67e4d0", "#007f77"}},
        {"@greenFill@",       {"#1a4c45", "#153f48", "#dbf7f0"}},
        {"@pink@",            {"#efaeb9", "#f2aada", "#bb3f80"}},
        {"@pinkFill@",        {"#4d3942", "#472d50", "#ffe5f2"}},
        {"@heroInk@",         {"#fff3cf", "#f4f7ff", "#852958"}},
        {"@heroSub@",         {"#d2eee5", "#c4d6ff", "#86496b"}},
        {"@headingFont@",     {"KaiTi", "Microsoft YaHei UI", "Microsoft YaHei UI"}},
        {"@radius@",          {"8px", "7px", "12px"}},
        {"@tile@",            {"12px", "10px", "17px"}},
        {"@iconRadius@",      {"18px", "10px", "18px"}}
    };
    css.replace("@background@", production ? "@canvas@" : "@warmCanvas@");
    if (!production && index != Rose) {
        // Warmer neutrals keep test mode distinct without tinting semantic or icon colors.
        struct WarmSurface { const char *name; const char *jade; const char *orbit; };
        static const WarmSurface surfaces[] = {
            {"@shell@", "#282927", "#252333"}, {"@panel@", "#2b3331", "#302e40"},
            {"@field@", "#232725", "#252436"}, {"@raised@", "#35403a", "#413a4e"},
            {"@outline@", "#646356", "#665c78"}, {"@line@", "#45463c", "#494052"}
        };
        for (const auto &surface : surfaces)
            css.replace(surface.name, index == Jade ? surface.jade : surface.orbit);
    }
    css.replace("@chevron@", index == Rose ? "chevron-plum.xpm" : "chevron-ice.xpm");
    for (const auto &token : tokens) css.replace(token.name, token.values[index]);
    return css;
}

QString defaultStyleSheet()
{
    return styleSheet(Orbit, true);
}

static void applyTheme(QWidget *window, QPushButton *button, int index, bool production)
{
    window->setProperty("workspaceTheme", index);
    window->setStyleSheet(styleSheet(index, production));
    button->setText(QStringLiteral("主题 · ") + themes[index].name);
    const QColor accent = button->palette().color(QPalette::ButtonText);
    button->setIcon(glyph(themes[index].icon, accent, 18));
    for (auto *action : button->menu()->actions()) {
        const int i = action->data().toInt();
        action->setChecked(index == i);
        action->setIcon(glyph(themes[i].icon, accent, 17));
    }
    for (int i = 0; i < 6; ++i) {
        auto *nav = window->findChild<QPushButton*>(i ? QString("navCategory%1").arg(i) : QString("btnSidebarHome"));
        if (!nav) continue;
        QIcon icon;
        icon.addPixmap(glyph(categoryIcon(i), nav->palette().color(QPalette::ButtonText), 20), QIcon::Normal, QIcon::Off);
        icon.addPixmap(glyph(categoryIcon(i), accent, 20), QIcon::Normal, QIcon::On);
        nav->setIcon(icon);
    }
    window->findChild<QPushButton*>("btnHeaderBack")->setIcon(glyph(Symbol::Back, accent, 18));
    window->findChild<QPushButton*>("btnOpenWebsite")->setIcon(glyph(Symbol::External, accent, 16));
    window->findChild<QPushButton*>("btnRefreshSession")->setIcon(glyph(Symbol::Refresh, accent, 15));
    window->update();
}

void installThemeMenu(QWidget *window, QPushButton *button, bool production)
{
    auto *menu = new QMenu(button);
    auto *group = new QActionGroup(menu);
    button->setMenu(menu);
    button->setAccessibleName(QStringLiteral("切换主题"));
    button->setToolTip(QStringLiteral("切换工作台主题"));
    QSettings settings(QSettings::defaultFormat(), QSettings::UserScope, "LemonCloud", "LemonWorkTool");
    const QString key = settings.value("workspace/theme").toString();
    int current = Orbit;
    for (int i = 0; i < 3; ++i) {
        if (key == themes[i].key) current = i;
        auto *action = menu->addAction(themes[i].name);
        action->setData(i);
        group->addAction(action);
        action->setCheckable(true);
        QObject::connect(action, &QAction::triggered, window, [=]() {
            applyTheme(window, button, i, production);
            QSettings prefs(QSettings::defaultFormat(), QSettings::UserScope, "LemonCloud", "LemonWorkTool");
            prefs.setValue("workspace/theme", themes[i].key);
        });
    }
    applyTheme(window, button, current, production);
}
} // namespace WorkspaceArt
