#pragma once

#include <vector>

#include <QWidget>

#include "adjustment_control_style.h"
#include "develop_params.h"

class QComboBox;
class QFormLayout;
class QSpinBox;
class QToolButton;
class QVBoxLayout;

namespace flexraw::core::develop
{
struct ClippingSummary;
struct ImageHistogram;
}  // namespace flexraw::core::develop

namespace flexraw::ui::editor
{

class HistogramWidget;
class AdjustmentParameterControl;
class HslMixerWidget;
class PresetPanel;
struct AdjustmentParameterConfiguration;

class DevelopPanel : public QWidget
{
    Q_OBJECT

public:
    // 목적: 기본 현상 파라미터를 조작하는 editor panel 초기화
    // 입력: parent: Qt 부모 widget
    // 출력: 초기화된 DevelopPanel 객체
    explicit DevelopPanel(QWidget* parent = nullptr);

    // 목적: Catalog Preset section을 adjustment scroll content의 선두에 조립
    // 입력: presetPanel: MainWindow가 소유권을 전달하는 concrete Preset panel
    // 출력: 부분 drawer에서도 Preset을 포함한 전체 adjustment content scroll 가능
    void setPresetPanel(PresetPanel* presetPanel);

    // 목적: Preset section과 scroll interaction은 유지하고 Develop adjustment control만 활성화 상태 변경
    // 입력: enabled: 현재 source에 Develop adjustment를 적용할 수 있으면 true
    // 출력: histogram, adjustment section과 reset action의 활성 상태 갱신
    void setAdjustmentControlsEnabled(bool enabled);

    // 목적: 현재 panel에 설정된 develop parameter 읽기 전용 참조 반환
    // 입력: 없음
    // 출력: 현재 DevelopParams 값 참조
    [[nodiscard]] const core::types::DevelopParams& params() const;

    // 목적: 외부 편집 상태를 panel control과 동기화
    // 입력: params: 표시하고 적용할 develop parameter 값
    // 출력: paramsChanged signal 발생
    void setParams(const core::types::DevelopParams& params);

    // 목적: 모든 현상 parameter를 기본값으로 복원
    // 입력: 없음
    // 출력: paramsChanged signal 발생
    void reset();

    // 목적: 현재 preview의 RGB와 휘도 histogram을 panel에 표시
    // 입력: histogram: worker가 계산한 preview histogram
    // 출력: histogram widget repaint 예약
    void setHistogram(const core::develop::ImageHistogram& histogram);

    // 목적: 현재 preview의 shadow/highlight clipping을 histogram indicator에 표시
    // 입력: clipping: shadow/highlight/전체 preview pixel 수
    // 출력: histogram clipping indicator 갱신
    void setClippingSummary(const core::develop::ClippingSummary& clipping);

    // 목적: current Final clipping 분석을 기다리는 상태 표시
    // 입력: 없음
    // 출력: 이전 분석값 대신 pending indicator 표시
    void setClippingAnalysisPending();

    // 목적: 새 preview를 기다리는 동안 이전 histogram 표시를 제거
    // 입력: 없음
    // 출력: histogram과 clipping indicator 초기화
    void clearHistogram();

    // 목적: navigation 또는 외부 state 전환 전에 진행 중인 adjustment transaction 종료
    // 입력: 없음
    // 출력: 진행 중인 조작이 있으면 adjustmentFinished signal 발생
    void finishActiveAdjustment();

    // 목적: 모든 Develop parameter 의미를 유지하며 adjustment presentation 교체
    // 입력: style: Classic 또는 Relative
    // 출력: style 변경은 paramsChanged나 history signal을 발생시키지 않음
    void setAdjustmentControlStyle(AdjustmentControlStyle style);

    // 목적: 현재 adjustment presentation preference 반환
    // 입력: 없음
    // 출력: Classic 또는 Relative style
    [[nodiscard]] AdjustmentControlStyle adjustmentControlStyle() const;

signals:
    // 목적: 사용자가 수정한 develop parameter를 editor 조립 계층에 전달
    // 입력: params: 갱신된 develop parameter 값
    // 출력: 없음
    void paramsChanged(const core::types::DevelopParams& params);

    // 목적: 연속 slider 또는 spin box 조작의 시작을 history 계층에 전달
    // 입력: 없음
    // 출력: 없음
    void adjustmentStarted();

    // 목적: 연속 slider 또는 spin box 조작의 종료를 history 계층에 전달
    // 입력: 없음
    // 출력: 없음
    void adjustmentFinished();

private:
    struct ParameterControlBinding
    {
        AdjustmentParameterControl* control{nullptr};
        float core::types::DevelopParams::* parameter{nullptr};
    };

    // 목적: 공통 label/value와 Classic/Relative presentation을 가진 parameter control 생성
    // 입력: layout: 추가 대상, configuration: 표시·범위·rate, parameter: 연결할 DevelopParams member,
    //       activatesCustomWhiteBalance: 변경 시 Custom White Balance로 전환할지 여부
    // 출력: 생성되어 layout과 parameter에 연결된 control
    AdjustmentParameterControl* addParameterControl(QFormLayout* layout,
                                                    const AdjustmentParameterConfiguration& configuration,
                                                    float core::types::DevelopParams::* parameter,
                                                    bool activatesCustomWhiteBalance = false);

    // 목적: 노출 control을 생성하고 DevelopParams::exposureEv에 연결
    // 입력: layout: control을 추가할 form layout
    // 출력: 없음
    void addExposureControl(QFormLayout* layout);

    // 목적: as-shot 또는 custom white balance control을 생성하고 DevelopParams에 연결
    // 입력: layout: control을 추가할 form layout
    // 출력: 없음
    void addWhiteBalanceControls(QFormLayout* layout);

    // 목적: 1~3 px 범위의 sharpening radius control을 생성하고 DevelopParams에 연결
    // 입력: layout: control을 추가할 form layout
    // 출력: 없음
    void addSharpeningRadiusControl(QFormLayout* layout);

    // 목적: 0~100% 범위의 sharpening masking control을 생성하고 DevelopParams에 연결
    // 입력: layout: control을 추가할 form layout
    // 출력: 없음
    void addSharpeningMaskingControl(QFormLayout* layout);

    // 목적: 지정된 정수 범위의 표준 develop control을 생성하고 parameter에 연결
    // 입력: layout: 추가 대상 layout, label: 표시명, objectName: test용 이름, parameter: 연결할 값, minimumValue:
    // 최솟값 출력: 없음
    void addNormalizedControl(QFormLayout* layout,
                              const QString& label,
                              const QString& objectName,
                              float core::types::DevelopParams::* parameter,
                              int minimumValue = -100);

    // 목적: 현재 DevelopParams 값을 모든 control에 signal 없이 반영
    // 입력: 없음
    // 출력: 없음
    void updateControls();

    // 목적: 현재 white balance mode에 맞춰 관련 control의 값과 활성 상태를 반영
    // 입력: 없음
    // 출력: 없음
    void updateWhiteBalanceControls();

    // 목적: history를 위한 조작 transaction을 아직 시작하지 않았으면 시작
    // 입력: 없음
    // 출력: adjustmentStarted signal 발생 가능
    void beginAdjustment();

    // 목적: history를 위한 현재 조작 transaction을 종료
    // 입력: 없음
    // 출력: adjustmentFinished signal 발생 가능
    void finishAdjustment();

    core::types::DevelopParams m_params;
    QComboBox* m_whiteBalanceModeCombo{nullptr};
    QSpinBox* m_whiteBalanceTemperatureSpinBox{nullptr};
    AdjustmentParameterControl* m_whiteBalanceTintControl{nullptr};
    HistogramWidget* m_histogramWidget{nullptr};
    HslMixerWidget* m_hslMixer{nullptr};
    QVBoxLayout* m_contentLayout{nullptr};
    QToolButton* m_resetButton{nullptr};
    std::vector<ParameterControlBinding> m_parameterControls;
    AdjustmentControlStyle m_adjustmentControlStyle{AdjustmentControlStyle::Classic};
    bool m_adjustmentInProgress{false};
};

}  // namespace flexraw::ui::editor
