#include "local_mask_panel.h"

#include <algorithm>
#include <cmath>
#include <limits>

#include <QCheckBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QLocale>
#include <QPushButton>
#include <QShortcut>
#include <QSignalBlocker>
#include <QSlider>
#include <QVBoxLayout>

namespace flexraw::ui::editor
{

LocalMaskPanel::LocalMaskPanel(QWidget* parent) : QWidget(parent)
{
    auto* layout = new QVBoxLayout(this);
    m_tool = new QPushButton(tr("Open local masks"), this);
    m_tool->setObjectName(QStringLiteral("localMaskTool"));
    layout->addWidget(m_tool);
    m_status = new QLabel(this);
    m_status->setObjectName(QStringLiteral("localMaskStatus"));
    layout->addWidget(m_status);
    m_list = new QListWidget(this);
    m_list->setObjectName(QStringLiteral("localMaskList"));
    layout->addWidget(m_list);
    const auto button = [this, layout](const QString& name, const QString& text) {
        auto* result = new QPushButton(text, this);
        result->setObjectName(name);
        layout->addWidget(result);
        return result;
    };
    m_linear = button(QStringLiteral("localMaskLinear"), tr("Add linear gradient"));
    m_radial = button(QStringLiteral("localMaskRadial"), tr("Add radial gradient"));
    m_edit = button(QStringLiteral("localMaskEdit"), tr("Edit selected mask"));
    m_exposure = new QLineEdit(this);
    m_exposure->setObjectName(QStringLiteral("localMaskExposure"));
    m_exposure->setAccessibleName(tr("Local exposure in EV"));
    layout->addWidget(new QLabel(tr("Local exposure (EV)"), this));
    layout->addWidget(m_exposure);
    initializeExposureSlider(*layout);
    m_enabled = new QCheckBox(tr("Enabled"), this);
    m_enabled->setObjectName(QStringLiteral("localMaskEnabled"));
    layout->addWidget(m_enabled);
    m_delete = button(QStringLiteral("localMaskDelete"), tr("Delete mask"));
    m_up = button(QStringLiteral("localMaskUp"), tr("Move up"));
    m_down = button(QStringLiteral("localMaskDown"), tr("Move down"));
    m_apply = button(QStringLiteral("localMaskApply"), tr("Apply"));
    m_cancel = button(QStringLiteral("localMaskCancel"), tr("Cancel"));
    m_undo = button(QStringLiteral("localMaskUndo"), tr("Undo"));
    m_redo = button(QStringLiteral("localMaskRedo"), tr("Redo"));
    m_error = new QLabel(this);
    m_error->setWordWrap(true);
    m_error->setObjectName(QStringLiteral("localMaskError"));
    layout->addWidget(m_error);
    connect(m_tool, &QPushButton::clicked, this, [this] { emit toolRequested(!m_entered); });
    connect(m_linear, &QPushButton::clicked, this, [this] {
        emit addRequested(core::client::NewLocalMaskKind::LinearGradient);
    });
    connect(m_radial, &QPushButton::clicked, this, [this] {
        emit addRequested(core::client::NewLocalMaskKind::RadialGradient);
    });
    connect(m_list, &QListWidget::currentRowChanged, this, [this](int row) {
        if (row >= 0 && static_cast<std::size_t>(row) < m_ids.size())
            emit selectionRequested(m_ids[static_cast<std::size_t>(row)]);
    });
    connect(m_edit, &QPushButton::clicked, this, &LocalMaskPanel::editRequested);
    connect(m_enabled, &QCheckBox::toggled, this, &LocalMaskPanel::enabledRequested);
    connect(m_delete, &QPushButton::clicked, this, &LocalMaskPanel::deleteRequested);
    connect(m_up, &QPushButton::clicked, this, [this] { emit moveRequested(-1); });
    connect(m_down, &QPushButton::clicked, this, [this] { emit moveRequested(1); });
    connect(m_apply, &QPushButton::clicked, this, &LocalMaskPanel::applyRequested);
    connect(m_cancel, &QPushButton::clicked, this, &LocalMaskPanel::cancelRequested);
    connect(m_undo, &QPushButton::clicked, this, &LocalMaskPanel::undoRequested);
    connect(m_redo, &QPushButton::clicked, this, &LocalMaskPanel::redoRequested);
    connect(m_exposure, &QLineEdit::editingFinished, this, [this] {
        const auto value = exposureValue();
        if (!value)
            m_error->setText(tr("Enter a finite exposure value."));
        else if (*value != m_displayedExposure)
            emit exposureRequested(*value);
    });
    for (auto key : {Qt::Key_Return, Qt::Key_Enter, Qt::Key_Escape})
    {
        auto* shortcut = new QShortcut(QKeySequence(key), this);
        shortcut->setContext(Qt::WidgetWithChildrenShortcut);
        connect(shortcut, &QShortcut::activated, this, [this, key] {
            if (key == Qt::Key_Escape && m_cancel->isEnabled())
                emit cancelRequested();
            else if (key != Qt::Key_Escape && m_apply->isEnabled())
                emit applyRequested();
        });
    }
    present({}, {}, {});
}

void LocalMaskPanel::initializeExposureSlider(QVBoxLayout& layout)
{
    m_exposureSlider = new QSlider(Qt::Horizontal, this);
    m_exposureSlider->setObjectName(QStringLiteral("localMaskExposureSlider"));
    m_exposureSlider->setAccessibleName(tr("Local exposure in EV"));
    m_exposureSlider->setRange(-500, 500);
    m_exposureSlider->setPageStep(10);
    layout.addWidget(m_exposureSlider);
    connect(m_exposureSlider, &QSlider::valueChanged, this, [this](int position) {
        const float value = static_cast<float>(static_cast<double>(position) / 500.0 * m_sliderExtent);
        m_exposure->setText(exposureText(value));
        if (value != m_displayedExposure)
            emit exposureRequested(value);
    });
    connect(m_exposure, &QLineEdit::textEdited, this, [this] {
        if (const auto value = exposureValue())
            synchronizeExposureSlider(*value);
    });
}

void LocalMaskPanel::synchronizeExposureSlider(float exposure)
{
    if (!std::isfinite(exposure))
        return;
    const QSignalBlocker blocker(m_exposureSlider);
    m_sliderExtent = std::max(m_sliderExtent, std::max(5.0, std::ceil(std::abs(static_cast<double>(exposure)))));
    const auto position = std::lround(static_cast<double>(exposure) / m_sliderExtent * 500.0);
    m_exposureSlider->setValue(static_cast<int>(position));
}

QString LocalMaskPanel::exposureText(float exposure) const
{
    const auto exact =
        std::abs(exposure) == std::numeric_limits<float>::max()
            ? locale().toString(static_cast<double>(exposure), 'g', std::numeric_limits<double>::max_digits10)
            : locale().toString(exposure, 'g', std::numeric_limits<float>::max_digits10);
    const auto compact = locale().toString(static_cast<double>(exposure), 'f', 2);
    bool valid = false;
    const auto parsed = locale().toDouble(compact, &valid);
    if (compact.size() < exact.size() && valid && std::isfinite(parsed) &&
        std::abs(parsed) <= std::numeric_limits<float>::max() && static_cast<float>(parsed) == exposure)
        return compact;
    return exact;
}

int LocalMaskPanel::selectedRow(std::optional<core::types::LocalMaskId> selected) const
{
    if (!selected)
        return -1;
    const auto found = std::find(m_ids.begin(), m_ids.end(), *selected);
    return found == m_ids.end() ? -1 : static_cast<int>(found - m_ids.begin());
}

std::optional<float> LocalMaskPanel::exposureValue() const
{
    bool valid = false;
    const double value = locale().toDouble(m_exposure->text(), &valid);
    return valid && std::isfinite(value) && std::abs(value) <= std::numeric_limits<float>::max()
               ? std::optional{static_cast<float>(value)}
               : std::nullopt;
}

void LocalMaskPanel::present(const core::client::EditorSnapshot& snapshot,
                             std::optional<core::types::LocalMaskId> selected,
                             const LocalMaskReadiness& readiness,
                             const QString& error)
{
    const QSignalBlocker listBlock(m_list), enabledBlock(m_enabled), exposureBlock(m_exposure);
    m_list->clear();
    m_ids.clear();
    const auto add = [this](const core::types::LocalExposureMask& mask) {
        m_ids.push_back(mask.id);
        const QString kind = std::holds_alternative<core::types::LinearGradientMask>(mask.geometry)
                                 ? tr("Linear gradient")
                                 : tr("Radial gradient");
        m_list->addItem(tr("%1 %2").arg(kind).arg(m_ids.size()));
    };
    for (const auto& mask : snapshot.sourceFixedLocalMasks.masks)
        add(mask);
    if (snapshot.localMaskDraft && snapshot.localMaskDraft->creating)
        add(snapshot.localMaskDraft->projectedMask);
    const core::types::LocalExposureMask* active = nullptr;
    if (selected)
    {
        const auto found = std::find_if(snapshot.sourceFixedLocalMasks.masks.begin(),
                                        snapshot.sourceFixedLocalMasks.masks.end(),
                                        [&](const auto& mask) { return mask.id == *selected; });
        if (found != snapshot.sourceFixedLocalMasks.masks.end())
            active = &*found;
        if (snapshot.localMaskDraft && snapshot.localMaskDraft->projectedMask.id == *selected)
            active = &snapshot.localMaskDraft->projectedMask;
    }
    const float exposure = active ? active->exposureEv : 0.0F;
    const auto session = readiness.ownDraft && snapshot.localMaskDraft ? snapshot.localMaskDraft->sessionId : 0;
    if (selected != m_selected || session != m_sessionId)
        m_sliderExtent = 5.0;
    if (selected != m_selected || session != m_sessionId || exposure != m_displayedExposure ||
        m_exposure->text().isEmpty())
        m_exposure->setText(exposureText(exposure));
    synchronizeExposureSlider(exposureValue().value_or(exposure));
    m_selected = selected;
    m_sessionId = session;
    m_displayedExposure = exposure;
    m_entered = readiness.entered;
    const int row = selectedRow(selected);
    m_list->setCurrentRow(row);
    m_enabled->setChecked(active && active->enabled);
    const bool discrete = readiness.mutationReady && !snapshot.anyEditActive && !snapshot.localMaskDraft;
    m_tool->setText(readiness.entered ? tr("Close local masks") : tr("Open local masks"));
    m_tool->setEnabled((readiness.entered || readiness.entryAllowed) && !snapshot.anyEditActive &&
                       !snapshot.localMaskDraft);
    m_linear->setEnabled(discrete);
    m_radial->setEnabled(discrete);
    m_list->setEnabled(!snapshot.anyEditActive && !snapshot.localMaskDraft);
    m_edit->setEnabled(discrete && row >= 0);
    m_enabled->setEnabled(discrete && row >= 0);
    m_delete->setEnabled(discrete && row >= 0);
    m_up->setEnabled(discrete && row > 0);
    m_down->setEnabled(discrete && row >= 0 && row + 1 < m_list->count());
    const bool editableDraft = readiness.ownDraft && snapshot.sourceProcessingAllowed && snapshot.localMaskDraft &&
                               !snapshot.localMaskDraft->invalidated && snapshot.maskProjection &&
                               snapshot.maskProjection->projectionId == snapshot.localMaskDraft->projectionId &&
                               snapshot.contentRevision == snapshot.localMaskDraft->baseContentRevision;
    m_exposure->setEnabled(editableDraft);
    m_exposureSlider->setEnabled(editableDraft);
    m_apply->setEnabled(editableDraft);
    m_cancel->setEnabled(readiness.ownDraft);
    const bool history =
        readiness.entered && readiness.entryAllowed && !snapshot.anyEditActive && !snapshot.localMaskDraft;
    m_undo->setEnabled(history && snapshot.canUndo);
    m_redo->setEnabled(history && snapshot.canRedo);
    m_status->setText(!readiness.entered      ? tr("Local masks are closed.")
                      : readiness.parentReady ? tr("Verified source ready.")
                                              : tr("Preparing verified source..."));
    m_error->setText(error);
}

}  // namespace flexraw::ui::editor
