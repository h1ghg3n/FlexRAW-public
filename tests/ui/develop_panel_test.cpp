#include <QApplication>
#include <QComboBox>
#include <QGroupBox>
#include <QLabel>
#include <QLayout>
#include <QObject>
#include <QScrollArea>
#include <QSlider>
#include <QSpinBox>
#include <QToolButton>

#include <gtest/gtest.h>

#include "adjustment_control.h"
#include "clipping.h"
#include "develop_panel.h"
#include "hsl_mixer_widget.h"
#include "preset_panel.h"

namespace flexraw::ui::editor
{
namespace
{

TEST(DevelopPanelTest, HostsPresetPanelInsideScrollableContent)
{
    DevelopPanel panel;
    auto* presetPanel = new PresetPanel();

    panel.setPresetPanel(presetPanel);

    QScrollArea* scrollArea = panel.findChild<QScrollArea*>(QStringLiteral("adjustmentsScrollArea"));
    ASSERT_NE(nullptr, scrollArea);
    ASSERT_NE(nullptr, scrollArea->widget());
    ASSERT_NE(nullptr, scrollArea->widget()->layout());
    EXPECT_TRUE(scrollArea->widget()->isAncestorOf(presetPanel));
    EXPECT_EQ(0, scrollArea->widget()->layout()->indexOf(presetPanel));
}

TEST(DevelopPanelTest, DisablesAdjustmentsWithoutDisablingHostedPreset)
{
    DevelopPanel panel;
    auto* presetPanel = new PresetPanel();
    panel.setPresetPanel(presetPanel);

    panel.setAdjustmentControlsEnabled(false);

    QWidget* adjustmentGroup = panel.findChild<QWidget*>(QStringLiteral("lightGroup"));
    QWidget* resetButton = panel.findChild<QWidget*>(QStringLiteral("resetDevelopButton"));
    ASSERT_NE(nullptr, adjustmentGroup);
    ASSERT_NE(nullptr, resetButton);
    EXPECT_TRUE(presetPanel->isEnabled());
    EXPECT_FALSE(adjustmentGroup->isEnabled());
    EXPECT_FALSE(resetButton->isEnabled());
}

TEST(DevelopPanelTest, ShowsClippingPercentagesBesideHistogramAndClearsTogether)
{
    DevelopPanel panel;
    QLabel* shadow = panel.findChild<QLabel*>(QStringLiteral("shadowClippingIndicator"));
    QLabel* highlight = panel.findChild<QLabel*>(QStringLiteral("highlightClippingIndicator"));
    ASSERT_NE(nullptr, shadow);
    ASSERT_NE(nullptr, highlight);
    EXPECT_EQ(QObject::tr("S —"), shadow->text());
    EXPECT_EQ(QObject::tr("H —"), highlight->text());
    EXPECT_FALSE(shadow->property("clippingActive").toBool());
    EXPECT_FALSE(highlight->property("clippingActive").toBool());
    EXPECT_EQ(QStringLiteral("unavailable"), shadow->property("clippingState").toString());
    EXPECT_EQ(QStringLiteral("unavailable"), highlight->property("clippingState").toString());

    panel.setClippingSummary({0, 0, 10000});
    EXPECT_EQ(QObject::tr("S 0.0%"), shadow->text());
    EXPECT_EQ(QObject::tr("H 0.0%"), highlight->text());
    EXPECT_FALSE(shadow->property("clippingActive").toBool());
    EXPECT_FALSE(highlight->property("clippingActive").toBool());
    EXPECT_EQ(QStringLiteral("none"), shadow->property("clippingState").toString());
    EXPECT_EQ(QStringLiteral("none"), highlight->property("clippingState").toString());

    panel.setClippingSummary({1, 1, 0, 1, 1});
    EXPECT_EQ(QObject::tr("S —"), shadow->text());
    EXPECT_EQ(QObject::tr("H —"), highlight->text());
    EXPECT_EQ(QStringLiteral("unavailable"), shadow->property("clippingState").toString());
    EXPECT_EQ(QStringLiteral("unavailable"), highlight->property("clippingState").toString());

    panel.setClippingSummary({0, 0, 10000, 1, 1250});
    EXPECT_EQ(QObject::tr("S △ <0.1%"), shadow->text());
    EXPECT_EQ(QObject::tr("H △ 12.5%"), highlight->text());
    EXPECT_EQ(QStringLiteral("near"), shadow->property("clippingState").toString());
    EXPECT_EQ(QStringLiteral("near"), highlight->property("clippingState").toString());
    EXPECT_TRUE(shadow->property("clippingActive").toBool());
    EXPECT_TRUE(highlight->property("clippingActive").toBool());
    EXPECT_TRUE(shadow->styleSheet().contains(QStringLiteral("#b57e00")));

    QSlider* exposureSlider = panel.findChild<QSlider*>(QStringLiteral("exposureSlider"));
    ASSERT_NE(nullptr, exposureSlider);
    exposureSlider->setValue(100);
    EXPECT_EQ(QObject::tr("S …"), shadow->text());
    EXPECT_EQ(QObject::tr("H …"), highlight->text());
    EXPECT_FALSE(shadow->property("clippingActive").toBool());
    EXPECT_FALSE(highlight->property("clippingActive").toBool());
    EXPECT_EQ(QStringLiteral("pending"), shadow->property("clippingState").toString());
    EXPECT_EQ(QStringLiteral("pending"), highlight->property("clippingState").toString());

    panel.setClippingSummary({1, 1250, 10000, 22, 88});

    EXPECT_EQ(QObject::tr("S ! <0.1%"), shadow->text());
    EXPECT_EQ(QObject::tr("H ! 12.5%"), highlight->text());
    EXPECT_TRUE(shadow->property("clippingActive").toBool());
    EXPECT_TRUE(highlight->property("clippingActive").toBool());
    EXPECT_EQ(QStringLiteral("hard"), shadow->property("clippingState").toString());
    EXPECT_EQ(QStringLiteral("hard"), highlight->property("clippingState").toString());
    EXPECT_TRUE(shadow->styleSheet().contains(QStringLiteral("#3874d6")));
    EXPECT_TRUE(highlight->styleSheet().contains(QStringLiteral("#e14943")));
    EXPECT_TRUE(highlight->styleSheet().contains(QStringLiteral("color: white")));
    EXPECT_TRUE(shadow->toolTip().contains(QStringLiteral("1")));
    EXPECT_TRUE(shadow->toolTip().contains(QStringLiteral("22")));
    EXPECT_TRUE(highlight->toolTip().contains(QStringLiteral("1250")));
    EXPECT_TRUE(highlight->toolTip().contains(QStringLiteral("88")));
    EXPECT_EQ(shadow->toolTip(), shadow->accessibleDescription());
    EXPECT_EQ(highlight->toolTip(), highlight->accessibleDescription());

    panel.clearHistogram();

    EXPECT_EQ(QObject::tr("S —"), shadow->text());
    EXPECT_EQ(QObject::tr("H —"), highlight->text());
    EXPECT_FALSE(shadow->property("clippingActive").toBool());
    EXPECT_FALSE(highlight->property("clippingActive").toBool());
    EXPECT_EQ(QStringLiteral("unavailable"), shadow->property("clippingState").toString());
    EXPECT_EQ(QStringLiteral("unavailable"), highlight->property("clippingState").toString());
    EXPECT_TRUE(shadow->styleSheet().isEmpty());
    EXPECT_TRUE(highlight->styleSheet().isEmpty());
}

TEST(DevelopPanelTest, EmitsParamsChangedForSliderInput)
{
    DevelopPanel panel;
    core::types::DevelopParams emittedParams;
    int signalCount = 0;
    QObject::connect(
        &panel, &DevelopPanel::paramsChanged, [&emittedParams, &signalCount](const core::types::DevelopParams& params) {
            emittedParams = params;
            ++signalCount;
        });

    QSlider* exposureSlider = panel.findChild<QSlider*>(QStringLiteral("exposureSlider"));
    ASSERT_NE(exposureSlider, nullptr);
    exposureSlider->setValue(150);

    EXPECT_EQ(signalCount, 1);
    EXPECT_FLOAT_EQ(emittedParams.exposureEv, 1.5F);
    EXPECT_FLOAT_EQ(panel.params().exposureEv, 1.5F);
}

TEST(DevelopPanelTest, StyleSwitchPreservesParamsWithoutCreatingHistoryEvent)
{
    DevelopPanel panel;
    core::types::DevelopParams params;
    params.exposureEv = 0.35F;
    panel.setParams(params);
    int paramsChangedCount = 0;
    int adjustmentStartedCount = 0;
    int adjustmentFinishedCount = 0;
    QObject::connect(&panel, &DevelopPanel::paramsChanged, [&paramsChangedCount](const core::types::DevelopParams&) {
        ++paramsChangedCount;
    });
    QObject::connect(&panel, &DevelopPanel::adjustmentStarted, [&adjustmentStartedCount] { ++adjustmentStartedCount; });
    QObject::connect(
        &panel, &DevelopPanel::adjustmentFinished, [&adjustmentFinishedCount] { ++adjustmentFinishedCount; });

    panel.setAdjustmentControlStyle(AdjustmentControlStyle::Relative);

    EXPECT_EQ(AdjustmentControlStyle::Relative, panel.adjustmentControlStyle());
    EXPECT_FLOAT_EQ(0.35F, panel.params().exposureEv);
    EXPECT_EQ(0, paramsChangedCount);
    EXPECT_EQ(0, adjustmentStartedCount);
    EXPECT_EQ(0, adjustmentFinishedCount);
    const QList<AdjustmentParameterControl*> controls = panel.findChildren<AdjustmentParameterControl*>();
    ASSERT_EQ(29, controls.size());
    for (const AdjustmentParameterControl* control : controls)
    {
        const bool hslControl = control->objectName().startsWith(QStringLiteral("hsl"));
        EXPECT_EQ(hslControl ? AdjustmentControlStyle::Classic : AdjustmentControlStyle::Relative,
                  control->controlStyle());
    }
}

TEST(DevelopPanelTest, HslEditPreservesOtherDevelopValuesAndChannels)
{
    DevelopPanel panel;
    core::types::DevelopParams initial;
    initial.exposureEv = 1.25F;
    initial.contrast = -0.2F;
    initial.hsl.channels[0].hue = -0.4F;
    initial.hsl.channels[5].luminance = 0.3F;
    panel.setParams(initial);
    HslMixerWidget* mixer = panel.findChild<HslMixerWidget*>(QStringLiteral("hslMixer"));
    ASSERT_NE(nullptr, mixer);
    mixer->findChild<QToolButton*>(QStringLiteral("hslBlueButton"))->click();
    core::types::DevelopParams published;
    int changedCount = 0;
    QObject::connect(
        &panel, &DevelopPanel::paramsChanged, [&published, &changedCount](const core::types::DevelopParams& params) {
            published = params;
            ++changedCount;
        });

    mixer->findChild<QSlider*>(QStringLiteral("hslSaturationSlider"))->setValue(25);

    ASSERT_EQ(1, changedCount);
    EXPECT_FLOAT_EQ(initial.exposureEv, published.exposureEv);
    EXPECT_FLOAT_EQ(initial.contrast, published.contrast);
    EXPECT_FLOAT_EQ(initial.hsl.channels[0].hue, published.hsl.channels[0].hue);
    EXPECT_FLOAT_EQ(0.25F, published.hsl.channels[5].saturation);
    EXPECT_FLOAT_EQ(initial.hsl.channels[5].luminance, published.hsl.channels[5].luminance);
}

TEST(DevelopPanelTest, ExternalHslSnapshotSynchronizesWithoutHistoryTransaction)
{
    DevelopPanel panel;
    HslMixerWidget* mixer = panel.findChild<HslMixerWidget*>(QStringLiteral("hslMixer"));
    ASSERT_NE(nullptr, mixer);
    mixer->findChild<QToolButton*>(QStringLiteral("hslMagentaButton"))->click();
    int adjustmentStartedCount = 0;
    int adjustmentFinishedCount = 0;
    QObject::connect(&panel, &DevelopPanel::adjustmentStarted, [&adjustmentStartedCount] { ++adjustmentStartedCount; });
    QObject::connect(
        &panel, &DevelopPanel::adjustmentFinished, [&adjustmentFinishedCount] { ++adjustmentFinishedCount; });
    core::types::DevelopParams snapshot;
    snapshot.hsl.channels[7] = {0.2F, -0.3F, 0.4F};

    panel.setParams(snapshot);

    EXPECT_EQ(20, mixer->findChild<QSlider*>(QStringLiteral("hslHueSlider"))->value());
    EXPECT_EQ(-30, mixer->findChild<QSlider*>(QStringLiteral("hslSaturationSlider"))->value());
    EXPECT_EQ(40, mixer->findChild<QSlider*>(QStringLiteral("hslLuminanceSlider"))->value());
    EXPECT_EQ(0, adjustmentStartedCount);
    EXPECT_EQ(0, adjustmentFinishedCount);
}

TEST(DevelopPanelTest, HslResetPublishesOneHistoryTransaction)
{
    DevelopPanel panel;
    core::types::DevelopParams initial;
    initial.exposureEv = 0.5F;
    initial.hsl.channels[0].hue = 0.4F;
    initial.hsl.channels[7].saturation = -0.6F;
    panel.setParams(initial);
    int adjustmentStartedCount = 0;
    int adjustmentFinishedCount = 0;
    QObject::connect(&panel, &DevelopPanel::adjustmentStarted, [&adjustmentStartedCount] { ++adjustmentStartedCount; });
    QObject::connect(
        &panel, &DevelopPanel::adjustmentFinished, [&adjustmentFinishedCount] { ++adjustmentFinishedCount; });

    panel.findChild<QToolButton*>(QStringLiteral("hslResetAllButton"))->click();

    EXPECT_EQ(core::types::HslParams{}, panel.params().hsl);
    EXPECT_FLOAT_EQ(0.5F, panel.params().exposureEv);
    EXPECT_EQ(1, adjustmentStartedCount);
    EXPECT_EQ(1, adjustmentFinishedCount);
}

TEST(DevelopPanelTest, UsesFullWidthCommonRowsForLightSliders)
{
    DevelopPanel panel;
    panel.resize(320, 900);
    panel.show();
    QApplication::processEvents();
    auto* exposureControl = panel.findChild<AdjustmentParameterControl*>(QStringLiteral("exposureAdjustmentControl"));
    auto* contrastControl = panel.findChild<AdjustmentParameterControl*>(QStringLiteral("contrastAdjustmentControl"));
    ASSERT_NE(nullptr, exposureControl);
    ASSERT_NE(nullptr, contrastControl);

    EXPECT_EQ(200, panel.minimumWidth());
    EXPECT_EQ(320, panel.maximumWidth());
    EXPECT_EQ(QSizePolicy::Expanding, exposureControl->sizePolicy().horizontalPolicy());
    EXPECT_EQ(QSizePolicy::Expanding, contrastControl->sizePolicy().horizontalPolicy());
    EXPECT_EQ(exposureControl->width(), contrastControl->width());
}

TEST(DevelopPanelTest, ReflowsHslChannelsAcrossSupportedDrawerWidths)
{
    DevelopPanel panel;
    panel.resize(200, 900);
    panel.show();
    QToolButton* colorMixerToggle = nullptr;
    for (QToolButton* button : panel.findChildren<QToolButton*>())
    {
        if (button->text() == QObject::tr("Color Mixer"))
        {
            colorMixerToggle = button;
            break;
        }
    }
    ASSERT_NE(nullptr, colorMixerToggle);
    colorMixerToggle->click();
    QApplication::processEvents();
    QToolButton* red = panel.findChild<QToolButton*>(QStringLiteral("hslRedButton"));
    QToolButton* yellow = panel.findChild<QToolButton*>(QStringLiteral("hslYellowButton"));
    ASSERT_NE(nullptr, red);
    ASSERT_NE(nullptr, yellow);
    EXPECT_NE(red->geometry().top(), yellow->geometry().top());

    panel.resize(320, 900);
    QApplication::processEvents();

    EXPECT_EQ(red->geometry().top(), yellow->geometry().top());
}

TEST(DevelopPanelTest, AppliesDehazeFromSlider)
{
    DevelopPanel panel;
    QSlider* dehazeSlider = panel.findChild<QSlider*>(QStringLiteral("dehazeSlider"));
    ASSERT_NE(dehazeSlider, nullptr);

    dehazeSlider->setValue(40);

    EXPECT_FLOAT_EQ(0.4F, panel.params().dehaze);
}

TEST(DevelopPanelTest, LimitsNoiseReductionSlidersToPositiveValues)
{
    DevelopPanel panel;
    QSlider* luminanceSlider = panel.findChild<QSlider*>(QStringLiteral("luminanceNoiseReductionSlider"));
    QSlider* colorSlider = panel.findChild<QSlider*>(QStringLiteral("colorNoiseReductionSlider"));
    ASSERT_NE(luminanceSlider, nullptr);
    ASSERT_NE(colorSlider, nullptr);

    luminanceSlider->setValue(35);
    colorSlider->setValue(60);

    EXPECT_EQ(0, luminanceSlider->minimum());
    EXPECT_EQ(0, colorSlider->minimum());
    EXPECT_FLOAT_EQ(0.35F, panel.params().luminanceNoiseReduction);
    EXPECT_FLOAT_EQ(0.6F, panel.params().colorNoiseReduction);
}

TEST(DevelopPanelTest, AppliesToneCurveFromSlider)
{
    DevelopPanel panel;
    QSlider* lightsSlider = panel.findChild<QSlider*>(QStringLiteral("toneCurveLightsSlider"));
    ASSERT_NE(lightsSlider, nullptr);

    lightsSlider->setValue(45);

    EXPECT_FLOAT_EQ(0.45F, panel.params().toneCurveLights);
}

TEST(DevelopPanelTest, AppliesPointCurveFromSlider)
{
    DevelopPanel panel;
    QSlider* midpointSlider = panel.findChild<QSlider*>(QStringLiteral("pointCurveMidtonesSlider"));
    ASSERT_NE(midpointSlider, nullptr);

    midpointSlider->setValue(-35);

    EXPECT_FLOAT_EQ(-0.35F, panel.params().pointCurveMidtones);
}

TEST(DevelopPanelTest, ScrollsAndCollapsesAdjustmentSections)
{
    DevelopPanel panel;
    QScrollArea* scrollArea = panel.findChild<QScrollArea*>(QStringLiteral("adjustmentsScrollArea"));
    QGroupBox* colorGroup = panel.findChild<QGroupBox*>(QStringLiteral("colorGroup"));
    QToolButton* colorToggle = nullptr;
    for (QToolButton* button : panel.findChildren<QToolButton*>())
    {
        if (button->text() == QStringLiteral("Color"))
        {
            colorToggle = button;
            break;
        }
    }

    ASSERT_NE(scrollArea, nullptr);
    ASSERT_NE(colorGroup, nullptr);
    ASSERT_NE(colorToggle, nullptr);
    EXPECT_EQ(Qt::ScrollBarAlwaysOff, scrollArea->horizontalScrollBarPolicy());
    EXPECT_EQ(Qt::ScrollBarAsNeeded, scrollArea->verticalScrollBarPolicy());
    EXPECT_EQ(QSizePolicy::Ignored, scrollArea->sizePolicy().verticalPolicy());
    EXPECT_TRUE(colorGroup->isHidden());

    colorToggle->click();

    EXPECT_FALSE(colorGroup->isHidden());
}

TEST(DevelopPanelTest, ResetRestoresAllDevelopParams)
{
    DevelopPanel panel;
    core::types::DevelopParams params;
    params.contrast = 0.6F;
    params.saturation = -0.5F;
    panel.setParams(params);

    panel.reset();

    EXPECT_FLOAT_EQ(panel.params().contrast, 0.0F);
    EXPECT_FLOAT_EQ(panel.params().saturation, 0.0F);
}

TEST(DevelopPanelTest, AppliesSharpeningMaskingFromSlider)
{
    DevelopPanel panel;
    QSlider* maskingSlider = panel.findChild<QSlider*>(QStringLiteral("sharpeningMaskingSlider"));
    ASSERT_NE(maskingSlider, nullptr);

    maskingSlider->setValue(65);

    EXPECT_EQ(0, maskingSlider->minimum());
    EXPECT_EQ(100, maskingSlider->maximum());
    EXPECT_FLOAT_EQ(0.65F, panel.params().sharpeningMasking);
}

TEST(DevelopPanelTest, EnablesCustomWhiteBalanceControlsForManualValues)
{
    DevelopPanel panel;
    QComboBox* modeCombo = panel.findChild<QComboBox*>(QStringLiteral("whiteBalanceModeCombo"));
    QSpinBox* temperatureSpinBox = panel.findChild<QSpinBox*>(QStringLiteral("whiteBalanceTemperatureSpinBox"));
    QSlider* tintSlider = panel.findChild<QSlider*>(QStringLiteral("whiteBalanceTintSlider"));
    ASSERT_NE(modeCombo, nullptr);
    ASSERT_NE(temperatureSpinBox, nullptr);
    ASSERT_NE(tintSlider, nullptr);

    EXPECT_FALSE(temperatureSpinBox->isEnabled());
    modeCombo->setCurrentIndex(1);
    temperatureSpinBox->setValue(5200);
    tintSlider->setValue(25);

    EXPECT_EQ(core::types::WhiteBalanceMode::Custom, panel.params().whiteBalanceMode);
    EXPECT_FLOAT_EQ(5200.0F, panel.params().whiteBalanceTemperatureKelvin);
    EXPECT_FLOAT_EQ(0.25F, panel.params().whiteBalanceTint);
    EXPECT_TRUE(temperatureSpinBox->isEnabled());
}

}  // namespace
}  // namespace flexraw::ui::editor
