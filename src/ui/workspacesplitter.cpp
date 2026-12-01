#include "ui/workspacesplitter.h"

#include "app/appsettings.h"

#include <QContextMenuEvent>
#include <QKeyEvent>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>

namespace MicArray {
namespace {

class PaneHandle final : public QSplitterHandle
{
public:
    PaneHandle(Qt::Orientation orientation, WorkspaceSplitter *splitter)
        : QSplitterHandle(orientation, splitter)
        , m_owner(splitter)
    {
        setFocusPolicy(Qt::StrongFocus);
        setAttribute(Qt::WA_Hover);
    }

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        const bool highlighted = underMouse() || hasFocus();
        const qreal thickness = highlighted ? 4 : 3;
        const QSizeF size = orientation() == Qt::Horizontal ? QSizeF(thickness, 32) : QSizeF(32, thickness);
        QRectF grip(QPointF(), size);
        grip.moveCenter(QRectF(rect()).center());
        painter.setPen(Qt::NoPen);
        painter.setBrush(palette().color(highlighted ? QPalette::Highlight : QPalette::Dark));
        painter.drawRoundedRect(grip, thickness / 2, thickness / 2);
    }

    void mouseDoubleClickEvent(QMouseEvent *event) override
    {
        if (event->button() == Qt::LeftButton) {
            m_owner->resetSizes();
            event->accept();
        } else {
            QSplitterHandle::mouseDoubleClickEvent(event);
        }
    }

    void keyPressEvent(QKeyEvent *event) override
    {
        const bool horizontal = orientation() == Qt::Horizontal;
        const int step = event->modifiers().testFlag(Qt::ShiftModifier) ? 40 : 8;
        if (event->key() == (horizontal ? Qt::Key_Left : Qt::Key_Up)) {
            nudge(-step);
        } else if (event->key() == (horizontal ? Qt::Key_Right : Qt::Key_Down)) {
            nudge(step);
        } else if (event->key() == Qt::Key_Home) {
            m_owner->resetSizes();
        } else {
            QSplitterHandle::keyPressEvent(event);
        }
    }

    void contextMenuEvent(QContextMenuEvent *event) override
    {
        QMenu menu(this);
        const bool horizontal = orientation() == Qt::Horizontal;
        menu.addAction(horizontal ? tr("向左调整") : tr("向上调整"), this, [this] { nudge(-24); });
        menu.addAction(horizontal ? tr("向右调整") : tr("向下调整"), this, [this] { nudge(24); });
        menu.addSeparator();
        menu.addAction(tr("恢复此分区布局"), m_owner, &WorkspaceSplitter::resetSizes);
        menu.exec(event->reason() == QContextMenuEvent::Keyboard ? mapToGlobal(rect().center()) : event->globalPos());
    }

private:
    void nudge(int distance)
    {
        moveSplitter((orientation() == Qt::Horizontal ? x() : y()) + distance);
    }

    WorkspaceSplitter *m_owner;
};

} // namespace

WorkspaceSplitter::WorkspaceSplitter(Qt::Orientation direction, const QString &name, AppSettings *settings, QWidget *parent)
    : QSplitter(direction, parent)
    , m_settings(settings)
{
    setObjectName(name);
    setHandleWidth(12);
    setChildrenCollapsible(false);
    connect(this, &QSplitter::splitterMoved, this, [this] {
        m_customized = true;
        if (m_settings) {
            m_settings->saveWorkspacePaneSizes(objectName(), sizes());
        }
    });
}

QSplitterHandle *WorkspaceSplitter::createHandle()
{
    return new PaneHandle(orientation(), this);
}

void WorkspaceSplitter::initialize(const QStringList &handleNames, std::function<QList<int>()> defaultSizes)
{
    m_defaultSizes = std::move(defaultSizes);
    for (int index = 1; index < count(); ++index) {
        auto *grip = handle(index);
        grip->setAccessibleName(handleNames.at(index - 1));
        grip->setToolTip(tr("%1\n拖动或使用方向键调整，双击恢复此分区布局。").arg(grip->accessibleName()));
    }
}

void WorkspaceSplitter::showEvent(QShowEvent *event)
{
    QSplitter::showEvent(event);
    if (!m_initialized) {
        m_initialized = true;
        const auto saved = m_settings ? m_settings->workspacePaneSizes(objectName()) : QList<int>{};
        m_customized = saved.size() == count();
        if (m_customized) {
            setSizes(saved);
        }
    }
    refreshDefaultSizes();
}

void WorkspaceSplitter::resizeEvent(QResizeEvent *event)
{
    QSplitter::resizeEvent(event);
    refreshDefaultSizes();
}

void WorkspaceSplitter::refreshDefaultSizes()
{
    if (m_initialized && !m_customized && m_defaultSizes) {
        setSizes(m_defaultSizes());
    }
}

void WorkspaceSplitter::resetSizes()
{
    m_customized = false;
    if (m_settings) {
        m_settings->saveWorkspacePaneSizes(objectName(), {});
    }
    refreshDefaultSizes();
}

} // namespace MicArray
