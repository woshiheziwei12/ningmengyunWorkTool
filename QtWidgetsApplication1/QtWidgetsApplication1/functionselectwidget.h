#pragma once
#include <QWidget>
#include <QVector>

class GlobalData;
class QPushButton;
class QGridLayout;
class QStackedWidget;
class QLineEdit;
class QLabel;
class QScrollArea;

class FunctionSelectWidget : public QWidget
{
    Q_OBJECT
public:
    explicit FunctionSelectWidget(GlobalData *globalData, QWidget *parent = nullptr);
    void showCategory(int category);
    int currentCategory() const;
    static QString categoryTitle(int category);
    static QString categoryDescription(int category);
    static int categoryForFunction(int functionId);
signals:
    void functionSelected(int functionId);
    void categoryChanged(int category);
protected:
    void resizeEvent(QResizeEvent *event) override;
private:
    struct CategoryPage {
        QScrollArea *scroll = nullptr;
        QGridLayout *grid = nullptr;
        QLineEdit *search = nullptr;
        QLabel *empty = nullptr;
        QLabel *heading = nullptr;
        QLabel *summary = nullptr;
        QLabel *shortcutsHeading = nullptr;
        QVector<QPushButton*> cards;
    };
    void reflowCards();
    void updateDailyReading();
    QLabel *m_readingTitle = nullptr;
    QStackedWidget *m_pages = nullptr;
    QVector<CategoryPage> m_categories;
    QVector<QPushButton*> m_shortcuts;
    QVector<QPushButton*> m_sections;
};
