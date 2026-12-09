#pragma once

#include <QLineEdit>

namespace zenny
{

class HotkeyEdit final : public QLineEdit
{
    Q_OBJECT

public:
    explicit HotkeyEdit(QWidget *parent = nullptr);

    QString hotkeyString() const;
    void setHotkeyString(const QString &hotkey);

protected:
    void keyPressEvent(QKeyEvent *event) override;
    void keyReleaseEvent(QKeyEvent *event) override;
};

} // namespace zenny
