cmake_minimum_required(VERSION 3.13)
project(libslic3r_gui)

include(PrecompiledHeader)

set(SLIC3R_GUI_SOURCES
    Config/Snapshot.cpp
    Config/Snapshot.hpp
    Config/Version.cpp
    Config/Version.hpp
    GUI/2DBed.cpp
    GUI/2DBed.hpp
    GUI/3DBed.cpp
    GUI/3DBed.hpp
    GUI/3DScene.cpp
    GUI/3DScene.hpp
    GUI/AMSMaterialsSetting.cpp
    GUI/AMSMaterialsSetting.hpp
    GUI/AMSSetting.cpp
    GUI/AMSSetting.hpp
    GUI/AboutDialog.cpp
    GUI/AboutDialog.hpp
    GUI/AmsMappingPopup.cpp
    GUI/AmsMappingPopup.hpp
    GUI/AmsWidgets.cpp
    GUI/AmsWidgets.hpp
    GUI/Auxiliary.cpp
    GUI/Auxiliary.hpp
    GUI/AuxiliaryDataViewModel.cpp
    GUI/AuxiliaryDataViewModel.hpp
    GUI/AuxiliaryDialog.cpp
    GUI/AuxiliaryDialog.hpp
    GUI/BBLStatusBar.cpp
    GUI/BBLStatusBar.hpp
    GUI/BBLStatusBarBind.cpp
    GUI/BBLStatusBarBind.hpp
    GUI/BBLStatusBarSend.cpp
    GUI/BBLStatusBarSend.hpp
    GUI/BBLTopbar.cpp
    GUI/BBLTopbar.hpp
    GUI/BackgroundSlicingProcess.cpp
    GUI/BackgroundSlicingProcess.hpp
    GUI/BedShapeDialog.cpp
    GUI/BedShapeDialog.hpp
    GUI/BindDialog.cpp
    GUI/BindDialog.hpp
    GUI/BitmapComboBox.cpp
    GUI/BitmapComboBox.hpp
    GUI/BonjourDialog.cpp
    GUI/BonjourDialog.hpp
    GUI/BufferTexture.cpp
    GUI/BufferTexture.hpp
    GUI/CaliHistoryDialog.cpp
    GUI/CaliHistoryDialog.hpp
    GUI/calib_dlg.cpp
    GUI/calib_dlg.hpp
    GUI/Calibration.cpp
    GUI/Calibration.hpp
    GUI/CalibrationPanel.cpp
    GUI/CalibrationPanel.hpp
    GUI/CalibrationWizard.cpp
    GUI/CalibrationWizard.hpp
    GUI/CalibrationWizardCaliPage.cpp
    GUI/CalibrationWizardCaliPage.hpp
    GUI/CalibrationWizardPage.cpp
    GUI/CalibrationWizardPage.hpp
    GUI/CalibrationWizardPresetPage.cpp
    GUI/CalibrationWizardPresetPage.hpp
    GUI/CalibrationWizardSavePage.cpp
    GUI/CalibrationWizardSavePage.hpp
    GUI/CalibrationWizardStartPage.cpp
    GUI/CalibrationWizardStartPage.hpp
    GUI/Camera.cpp
    GUI/Camera.hpp
    GUI/CameraPopup.cpp
    GUI/CameraPopup.hpp
    GUI/CameraUtils.cpp
    GUI/CameraUtils.hpp
    GUI/CloneDialog.cpp
    GUI/CloneDialog.hpp
    GUI/ConfigManipulation.cpp
    GUI/ConfigManipulation.hpp
    GUI/ConfigWizard.cpp
    GUI/ConfigWizard.hpp
    GUI/ConfigWizard_private.hpp
    GUI/ConnectPrinter.cpp
    GUI/ConnectPrinter.hpp
    GUI/CreatePresetsDialog.cpp
    GUI/CreatePresetsDialog.hpp
    GUI/DailyTips.cpp
    GUI/DailyTips.hpp
    GUI/DesktopIntegrationDialog.cpp
    GUI/DesktopIntegrationDialog.hpp
    GUI/DeviceManager.cpp
    GUI/DeviceManager.hpp
    GUI/DownloadManager.cpp
    GUI/DownloadManager.hpp
    GUI/DownloadProgressDialog.cpp
    GUI/DownloadProgressDialog.hpp
    GUI/Downloader.cpp
    GUI/Downloader.hpp
    GUI/DownloaderFileGet.cpp
    GUI/DownloaderFileGet.hpp
    GUI/DragCanvas.cpp
    GUI/DragCanvas.hpp
    GUI/EditGCodeDialog.cpp
    GUI/EditGCodeDialog.hpp
    GUI/ExtraRenderers.cpp
    GUI/ExtraRenderers.hpp
    GUI/ExtruderColorIcons.cpp
    GUI/ExtrusionCalibration.cpp
    GUI/ExtrusionCalibration.hpp
    GUI/Field.cpp
    GUI/Field.hpp
    GUI/FilamentColorDialog.cpp
    GUI/FilamentColorDialog.hpp
    GUI/FilamentColorUtils.cpp
    GUI/FilamentColorUtils.hpp
    GUI/FilamentGroupDialog.cpp
    GUI/FilamentGroupDialog.hpp
    GUI/FileArchiveDialog.cpp
    GUI/FileArchiveDialog.hpp
    GUI/FlowTypeHelper.cpp
    GUI/FlowTypeHelper.hpp
    GUI/GCodeViewer.cpp
    GUI/GCodeViewer.hpp
    GUI/GLCanvas3D.cpp
    GUI/GLCanvas3D.hpp
    GUI/GLPickingBuffer.cpp
    GUI/GLPickingBuffer.hpp
    GUI/SoftShadowRenderer.cpp
    GUI/SoftShadowRenderer.hpp
    GUI/GLModel.cpp
    GUI/GLModel.hpp
    GUI/GLSelectionRectangle.cpp
    GUI/GLSelectionRectangle.hpp
    GUI/AO/AOConfig.cpp
    GUI/AO/AOConfig.hpp
    GUI/AO/AOFullscreenPass.cpp
    GUI/AO/AOFullscreenPass.hpp
    GUI/AO/AOGLUtils.cpp
    GUI/AO/AOGLUtils.hpp
    GUI/AO/AOObserver.hpp
    GUI/AO/AOPlan.cpp
    GUI/AO/AOPlan.hpp
    GUI/AO/AOShaderNames.hpp
    GUI/AO/AOTypes.cpp
    GUI/AO/AOTypes.hpp
    GUI/AO/GLAOCompositor.cpp
    GUI/AO/GLAOCompositor.hpp
    GUI/AO/GLAOComputeBackend.cpp
    GUI/AO/GLAOComputeBackend.hpp
    GUI/AO/GLAOFeature.cpp
    GUI/AO/GLAOFeature.hpp
    GUI/AO/GLAOFragmentBackend.cpp
    GUI/AO/GLAOFragmentBackend.hpp
    GUI/AO/GLAOInputs.cpp
    GUI/AO/GLAOInputs.hpp
    GUI/AO/GLAOProgramCatalog.cpp
    GUI/AO/GLAOProgramCatalog.hpp
    GUI/GLAOFrameTarget.cpp
    GUI/GLAOFrameTarget.hpp
    GUI/SceneRenderStage.hpp
    GUI/GLShader.cpp
    GUI/GLShader.hpp
    GUI/GLShadersManager.cpp
    GUI/GLShadersManager.hpp
    GUI/GLSubTextureBindRenderer.cpp
    GUI/GLSubTextureBindRenderer.hpp
    GUI/GLTexture.cpp
    GUI/GLTexture.hpp
    GUI/GLToolbarBackgroundTextureCache.cpp
    GUI/GLToolbarBackgroundTextureCache.hpp
    GUI/GLToolbar.cpp
    GUI/GLToolbar.hpp
    GUI/GUI.cpp
    GUI/GUI.hpp
    GUI/GUI_App.cpp
    GUI/GUI_App.hpp
    GUI/GUI_AuxiliaryList.cpp
    GUI/GUI_AuxiliaryList.hpp
    GUI/GUI_Colors.cpp
    GUI/GUI_Colors.hpp
    GUI/GUI_Factories.cpp
    GUI/GUI_Factories.hpp
    GUI/GUI_Geometry.cpp
    GUI/GUI_Geometry.hpp
    GUI/GUI_Init.cpp
    GUI/GUI_Init.hpp
    GUI/GUI_ObjectLayers.cpp
    GUI/GUI_ObjectLayers.hpp
    GUI/GUI_ObjectList.cpp
    GUI/GUI_ObjectList.hpp
    GUI/GUI_ObjectSettings.cpp
    GUI/GUI_ObjectSettings.hpp
    GUI/GUI_ObjectTable.cpp
    GUI/GUI_ObjectTable.hpp
    GUI/GUI_ObjectTableSettings.cpp
    GUI/GUI_ObjectTableSettings.hpp
    GUI/GUI_Preview.cpp
    GUI/GUI_Preview.hpp
    GUI/GUI_Utils.cpp
    GUI/GUI_Utils.hpp
    GUI/GenericDownloadDialog.cpp
    GUI/GenericDownloadDialog.hpp
    GUI/Gizmos/GLGizmoAssembly.cpp
    GUI/Gizmos/GLGizmoAssembly.hpp
    GUI/Gizmos/GLGizmoBase.cpp
    GUI/Gizmos/GLGizmoBase.hpp
    GUI/Gizmos/GLGizmoBrimEars.cpp
    GUI/Gizmos/GLGizmoBrimEars.hpp
    GUI/Gizmos/GLGizmoCut.cpp
    GUI/Gizmos/GLGizmoCut.hpp
    GUI/Gizmos/GLGizmoLocalSubdivision.cpp
    GUI/Gizmos/GLGizmoLocalSubdivision.hpp
    GUI/Gizmos/GLGizmoEmboss.cpp
    GUI/Gizmos/GLGizmoEmboss.hpp
    GUI/Gizmos/GLGizmoFdmSupports.cpp
    GUI/Gizmos/GLGizmoFdmSupports.hpp
    GUI/Gizmos/GLGizmoFlatten.cpp
    GUI/Gizmos/GLGizmoFlatten.hpp
    GUI/Gizmos/GLGizmoFuzzySkin.cpp
    GUI/Gizmos/GLGizmoFuzzySkin.hpp
    GUI/Gizmos/GLGizmoMeasure.cpp
    GUI/Gizmos/GLGizmoMeasure.hpp
    GUI/Gizmos/GLGizmoMeshBoolean.cpp
    GUI/Gizmos/GLGizmoMeshBoolean.hpp
    GUI/Gizmos/GLGizmoMmuSegmentation.cpp
    GUI/Gizmos/GLGizmoMmuSegmentation.hpp
    GUI/Gizmos/GLGizmoMove.cpp
    GUI/Gizmos/GLGizmoMove.hpp
    GUI/Gizmos/GLGizmoPainterBase.cpp
    GUI/Gizmos/GLGizmoPainterBase.hpp
    GUI/Gizmos/GLGizmoRotate.cpp
    GUI/Gizmos/GLGizmoRotate.hpp
    GUI/Gizmos/GLGizmoSVG.cpp
    GUI/Gizmos/GLGizmoSVG.hpp
    GUI/Gizmos/GLGizmoScale.cpp
    GUI/Gizmos/GLGizmoScale.hpp
    GUI/Gizmos/GLGizmoSeam.cpp
    GUI/Gizmos/GLGizmoSeam.hpp
    GUI/Gizmos/GLGizmoSimplify.cpp
    GUI/Gizmos/GLGizmoSimplify.hpp
    GUI/Gizmos/GLGizmosCommon.cpp
    GUI/Gizmos/GLGizmosCommon.hpp
    GUI/Gizmos/GLGizmosManager.cpp
    GUI/Gizmos/GLGizmosManager.hpp
    GUI/Gizmos/GizmoObjectManipulation.cpp
    GUI/Gizmos/GizmoObjectManipulation.hpp
    GUI/HMS.cpp
    GUI/HMS.hpp
    GUI/HMSPanel.cpp
    GUI/HMSPanel.hpp
    GUI/HighFlowCompat.cpp
    GUI/HighFlowCompat.hpp
    GUI/HintNotification.cpp
    GUI/HintNotification.hpp
    GUI/HttpServer.cpp
    GUI/HttpServer.hpp
    GUI/IMSlider.cpp
    GUI/IMSlider.hpp
    GUI/IMToolbar.cpp
    GUI/IMToolbar.hpp
    GUI/IconManager.cpp
    GUI/IconManager.hpp
    GUI/ImGuiWrapper.cpp
    GUI/ImGuiWrapper.hpp
    GUI/ImageGrid.cpp
    GUI/ImageGrid.h
    GUI/InstanceCheck.cpp
    GUI/InstanceCheck.hpp
    GUI/Jobs/ArrangeJob.cpp
    GUI/Jobs/ArrangeJob.hpp
    GUI/Jobs/BindJob.cpp
    GUI/Jobs/BindJob.hpp
    GUI/Jobs/BoostThreadWorker.cpp
    GUI/Jobs/BoostThreadWorker.hpp
    GUI/Jobs/BusyCursorJob.hpp
    GUI/Jobs/CreateFontNameImageJob.cpp
    GUI/Jobs/CreateFontNameImageJob.hpp
    GUI/Jobs/CreateFontStyleImagesJob.cpp
    GUI/Jobs/CreateFontStyleImagesJob.hpp
    GUI/Jobs/EmbossJob.cpp
    GUI/Jobs/EmbossJob.hpp
    GUI/Jobs/FillBedJob.cpp
    GUI/Jobs/FillBedJob.hpp
    GUI/Jobs/Job.hpp
    GUI/Jobs/NotificationProgressIndicator.cpp
    GUI/Jobs/NotificationProgressIndicator.hpp
    GUI/Jobs/OAuthJob.cpp
    GUI/Jobs/OAuthJob.hpp
    GUI/Jobs/OrientJob.cpp
    GUI/Jobs/OrientJob.hpp
    GUI/Jobs/PlaterWorker.hpp
    GUI/Jobs/PrintJob.cpp
    GUI/Jobs/PrintJob.hpp
    GUI/Jobs/ProgressIndicator.hpp
    GUI/Jobs/RotoptimizeJob.cpp
    GUI/Jobs/RotoptimizeJob.hpp
    GUI/Jobs/SLAImportDialog.hpp
    GUI/Jobs/SLAImportJob.cpp
    GUI/Jobs/SLAImportJob.hpp
    GUI/Jobs/SendJob.cpp
    GUI/Jobs/SendJob.hpp
    GUI/Jobs/ThreadSafeQueue.hpp
    GUI/Jobs/UpgradeNetworkJob.cpp
    GUI/Jobs/UpgradeNetworkJob.hpp
    GUI/Jobs/Worker.hpp
    GUI/KBShortcutsDialog.cpp
    GUI/KBShortcutsDialog.hpp
    GUI/MainFrame.cpp
    GUI/MainFrame.hpp
    GUI/MarkdownTip.cpp
    GUI/MarkdownTip.hpp
    GUI/MediaFilePanel.cpp
    GUI/MediaFilePanel.h
    GUI/MediaPlayCtrl.cpp
    GUI/MediaPlayCtrl.h
    GUI/MeshUtils.cpp
    GUI/MeshUtils.hpp
    GUI/MixedColorMatchHelpers.cpp
    GUI/MixedColorMatchHelpers.hpp
    GUI/MixedColorMatchPanel.cpp
    GUI/MixedColorMatchPanel.hpp
    GUI/MixedFilamentBadge.cpp
    GUI/MixedFilamentBadge.hpp
    GUI/MixedFilamentBatchDialog.cpp
    GUI/MixedFilamentBatchDialog.hpp
    GUI/MixedFilamentColorMapPanel.cpp
    GUI/MixedFilamentColorMapPanel.hpp
    GUI/MixedFilamentDialog.cpp
    GUI/MixedFilamentDialog.hpp
    GUI/MixedGradientSelector.cpp
    GUI/MixedGradientSelector.hpp
    GUI/ModelMall.cpp
    GUI/ModelMall.hpp
    GUI/Monitor.cpp
    GUI/Monitor.hpp
    GUI/MonitorBasePanel.cpp
    GUI/MonitorBasePanel.h
    GUI/MonitorPage.cpp
    GUI/MonitorPage.hpp
    GUI/Mouse3DController.cpp
    GUI/Mouse3DController.hpp
    GUI/MsgDialog.cpp
    GUI/MsgDialog.hpp
    GUI/MultiMachine.cpp
    GUI/MultiMachine.hpp
    GUI/MultiMachineManagerPage.cpp
    GUI/MultiMachineManagerPage.hpp
    GUI/MultiMachinePage.cpp
    GUI/MultiMachinePage.hpp
    GUI/MultiPrintJob.cpp
    GUI/MultiPrintJob.hpp
    GUI/MultiSendMachineModel.cpp
    GUI/MultiSendMachineModel.hpp
    GUI/MultiTaskManagerPage.cpp
    GUI/MultiTaskManagerPage.hpp
    GUI/MultiTaskModel.cpp
    GUI/MultiTaskModel.hpp
    GUI/NetworkTestDialog.cpp
    GUI/NetworkTestDialog.hpp
    GUI/Notebook.cpp
    GUI/Notebook.hpp
    GUI/NotificationManager.cpp
    GUI/NotificationManager.hpp
    GUI/OAuthDialog.cpp
    GUI/OAuthDialog.hpp
    GUI/MixedFilamentManageDialog.cpp
    GUI/MixedFilamentManageDialog.hpp
    GUI/MixedFilamentManageWidgets.cpp
    GUI/MixedFilamentManageWidgets.hpp
    GUI/TextureImportDialog.cpp
    GUI/TextureImportDialog.hpp
    GUI/OG_CustomCtrl.cpp
    GUI/OG_CustomCtrl.hpp
    GUI/ObjColorDialog.cpp
    GUI/ObjColorDialog.hpp
    GUI/ObjectDataViewModel.cpp
    GUI/ObjectDataViewModel.hpp
    GUI/OpenGLManager.cpp
    GUI/OpenGLManager.hpp
    GUI/OptionsGroup.cpp
    GUI/OptionsGroup.hpp
    GUI/ParamsDialog.cpp
    GUI/ParamsDialog.hpp
    GUI/ParamsPanel.cpp
    GUI/ParamsPanel.hpp
    GUI/PartPlate.cpp
    GUI/PartPlate.hpp
    GUI/PathData.cpp
    GUI/PathData.hpp
    GUI/PathRenderer.cpp
    GUI/PathRenderer.hpp
    GUI/PhysicalPrinterDialog.cpp
    GUI/PhysicalPrinterDialog.hpp
    GUI/PlateSettingsDialog.cpp
    GUI/PlateSettingsDialog.hpp
    GUI/Plater.cpp
    GUI/Plater.hpp
    GUI/Preferences.cpp
    GUI/Preferences.hpp
    GUI/PresetComboBoxes.cpp
    GUI/PresetComboBoxes.hpp
    GUI/FilamentDropDown.cpp
    GUI/FilamentDropDown.hpp
    GUI/FilamentSort.cpp
    GUI/FilamentSort.hpp
    GUI/PlaterFilamentComboBox.cpp
    GUI/PlaterFilamentComboBox.hpp
    GUI/PresetHints.cpp
    GUI/PresetHints.hpp
    GUI/PrintHostDialogs.cpp
    GUI/PrintHostDialogs.hpp
    GUI/PrintOptionsDialog.cpp
    GUI/PrintOptionsDialog.hpp
    GUI/Printer/PrinterFileSystem.cpp
    GUI/Printer/PrinterFileSystem.h
    GUI/PrinterCloudAuthDialog.cpp
    GUI/PrinterCloudAuthDialog.hpp
    GUI/PrinterWebView.cpp
    GUI/PrinterWebView.hpp
    GUI/PrivacyUpdateDialog.cpp
    GUI/PrivacyUpdateDialog.hpp
    GUI/ProgressStatusBar.cpp
    GUI/ProgressStatusBar.hpp
    GUI/Project.cpp
    GUI/Project.hpp
    GUI/ProjectDirtyStateManager.cpp
    GUI/ProjectDirtyStateManager.hpp
    GUI/PublishDialog.cpp
    GUI/PublishDialog.hpp
    GUI/RammingChart.cpp
    GUI/RammingChart.hpp
    GUI/RecenterDialog.cpp
    GUI/RecenterDialog.hpp
    GUI/ReleaseNote.cpp
    GUI/ReleaseNote.hpp
    GUI/RemovableDriveManager.cpp
    GUI/RemovableDriveManager.hpp
    GUI/SMPhysicalPrinterDialog.cpp
    GUI/SMPhysicalPrinterDialog.hpp
    GUI/SSWCP.cpp
    GUI/SSWCP.hpp
    GUI/SavePresetDialog.cpp
    GUI/SavePresetDialog.hpp
    GUI/SceneRaycaster.cpp
    GUI/SceneRaycaster.hpp
    GUI/Search.cpp
    GUI/Search.hpp
    GUI/SelectMachine.cpp
    GUI/SelectMachine.hpp
    GUI/SelectMachinePop.cpp
    GUI/SelectMachinePop.hpp
    GUI/Selection.cpp
    GUI/Selection.hpp
    GUI/SendMultiMachinePage.cpp
    GUI/SendMultiMachinePage.hpp
    GUI/SendSystemInfoDialog.cpp
    GUI/SendSystemInfoDialog.hpp
    GUI/SendToPrinter.cpp
    GUI/SendToPrinter.hpp
    GUI/SingleChoiceDialog.cpp
    GUI/SingleChoiceDialog.hpp
    GUI/SliceInfoPanel.cpp
    GUI/SliceInfoPanel.hpp
    GUI/SliceModePopup.cpp
    GUI/SliceModePopup.hpp
    GUI/SlicingProgressNotification.cpp
    GUI/SlicingProgressNotification.hpp
    GUI/StatusPanel.cpp
    GUI/StatusPanel.hpp
    GUI/StepMeshDialog.cpp
    GUI/StepMeshDialog.hpp
    GUI/SupportFilamentDialogs.cpp
    GUI/SupportFilamentDialogs.hpp
    GUI/SurfaceDrag.cpp
    GUI/SurfaceDrag.hpp
    GUI/Tab.cpp
    GUI/SupportMaterialRecommendation.cpp
    GUI/Tab.hpp
    GUI/TabButton.cpp
    GUI/TabButton.hpp
    GUI/Tabbook.cpp
    GUI/Tabbook.hpp
    GUI/TaskManager.cpp
    GUI/TaskManager.hpp
    GUI/TextLines.cpp
    GUI/TextLines.hpp
    GUI/ThumbnailView.hpp
    GUI/TickCode.cpp
    GUI/TickCode.hpp
    GUI/Timelapse/TimelapseDownloadPopup.cpp
    GUI/Timelapse/TimelapseDownloadPopup.hpp
    GUI/UnsavedChangesDialog.cpp
    GUI/UnsavedChangesDialog.hpp
    GUI/UpdateDialogs.cpp
    GUI/UpdateDialogs.hpp
    GUI/UpgradePanel.cpp
    GUI/UpgradePanel.hpp
    GUI/UserManager.cpp
    GUI/UserManager.hpp
    GUI/UserNotification.cpp
    GUI/UserNotification.hpp
    GUI/WebDeviceDialog.cpp
    GUI/WebDeviceDialog.hpp
    GUI/WebDownPluginDlg.cpp
    GUI/WebDownPluginDlg.hpp
    GUI/WebGuideDialog.cpp
    GUI/WebGuideDialog.hpp
    GUI/WebPreprintDialog.cpp
    GUI/WebPreprintDialog.hpp
    GUI/WebPresetDialog.cpp
    GUI/WebPresetDialog.hpp
    GUI/WebUrlDialog.cpp
    GUI/WebUrlDialog.hpp
    GUI/WebUserLoginDialog.cpp
    GUI/WebUserLoginDialog.hpp
    GUI/WebViewDialog.cpp
    GUI/WebViewDialog.hpp
    GUI/Widgets/AMSControl.cpp
    GUI/Widgets/AMSControl.hpp
    GUI/Widgets/AMSItem.cpp
    GUI/Widgets/AMSItem.hpp
    GUI/Widgets/Accordion.cpp
    GUI/Widgets/Accordion.hpp
    GUI/Widgets/FanControl.cpp
    GUI/Widgets/FanControl.hpp
    GUI/Widgets/ProgressDialog.cpp
    GUI/Widgets/ProgressDialog.hpp
    GUI/Widgets/SideMenuPopup.cpp
    GUI/Widgets/SideMenuPopup.hpp
    GUI/Widgets/SideTools.cpp
    GUI/Widgets/SideTools.hpp
    GUI/Widgets/WebView.cpp
    GUI/Widgets/WebView.hpp
    GUI/WipeTowerDialog.cpp
    GUI/filamentsync/FilamentColorMapBox.cpp
    GUI/filamentsync/FilamentColorMapBox.hpp
    GUI/filamentsync/FilamentColorMapBoxGroup.cpp
    GUI/filamentsync/FilamentColorMapBoxGroup.hpp
    GUI/filamentsync/FilamentData.hpp
    GUI/filamentsync/FilamentScrollBar.cpp
    GUI/filamentsync/FilamentScrollBar.hpp
    GUI/filamentsync/FilamentSyncAlgorithm.cpp
    GUI/filamentsync/FilamentSyncAlgorithm.hpp
    GUI/filamentsync/MachineFilamentPicker.cpp
    GUI/filamentsync/MachineFilamentPicker.hpp
    GUI/filamentsync/PlaterPreview.cpp
    GUI/filamentsync/PlaterPreview.hpp
    GUI/filamentsync/SyncConfirmDialog.cpp
    GUI/filamentsync/SyncConfirmDialog.hpp
    GUI/filamentsync/SyncFilamentColorDialog.cpp
    GUI/filamentsync/SyncFilamentColorDialog.hpp
    GUI/format.hpp
    GUI/wxExtensions.cpp
    GUI/wxExtensions.hpp
    pchheader.cpp
    pchheader.hpp
    Utils/ASCIIFolding.cpp
    Utils/ASCIIFolding.hpp
    Utils/AstroBox.cpp
    Utils/AstroBox.hpp
    Utils/Bonjour.cpp
    Utils/Bonjour.hpp
    Utils/CalibUtils.cpp
    Utils/CalibUtils.hpp
    Utils/SnapTelemetry.hpp
    Utils/ColorSpaceConvert.cpp
    Utils/ColorSpaceConvert.hpp
    Utils/ConnectionProcessManager.cpp
    Utils/ConnectionProcessManager.hpp
    Utils/CpuMemory.cpp
    Utils/CpuMemory.hpp
    Utils/CrealityPrint.cpp
    Utils/CrealityPrint.hpp
    Utils/Duet.cpp
    Utils/Duet.hpp
    Utils/ESP3D.cpp
    Utils/ESP3D.hpp
    Utils/ElegooLink.cpp
    Utils/ElegooLink.hpp
    Utils/EmbossStyleManager.cpp
    Utils/EmbossStyleManager.hpp
    Utils/FileDecrypt.cpp
    Utils/FileDecrypt.hpp
    Utils/FileHelp.cpp
    Utils/FileHelp.hpp
    Utils/FixModelByWin10.cpp
    Utils/FixModelByWin10.hpp
    Utils/FlashAir.cpp
    Utils/FlashAir.hpp
    Utils/Flashforge.cpp
    Utils/Flashforge.hpp
    Utils/FontConfigHelp.cpp
    Utils/FontConfigHelp.hpp
    Utils/Frustum.cpp
    Utils/Frustum.hpp
    Utils/GatewayProtocol.cpp
    Utils/GatewayProtocol.hpp
    Utils/GatewayDevice.cpp
    Utils/GatewayDevice.hpp
    Utils/GatewayAccount.cpp
    Utils/GatewayAccount.hpp
    Utils/GatewayService.cpp
    Utils/GatewayService.hpp
    Utils/HexFile.cpp
    Utils/HexFile.hpp
    Utils/Http.cpp
    Utils/Http.hpp
    Utils/InstanceID.cpp
    Utils/InstanceID.hpp
    Utils/MKS.cpp
    Utils/MKS.hpp
    Utils/MQTT.cpp
    Utils/MQTT.hpp
    Utils/MoonRaker.cpp
    Utils/MoonRaker.hpp
    Utils/NetworkAgent.cpp
    Utils/NetworkAgent.hpp
    Utils/Obico.cpp
    Utils/Obico.hpp
    Utils/OctoPrint.cpp
    Utils/OctoPrint.hpp
    Utils/PresetUpdater.cpp
    Utils/PresetUpdater.hpp
    Utils/PrintHost.cpp
    Utils/PrintHost.hpp
    Utils/Process.cpp
    Utils/Process.hpp
    Utils/Profile.hpp
    Utils/ProfileDescription.hpp
    Utils/RaycastManager.cpp
    Utils/RaycastManager.hpp
    Utils/Repetier.cpp
    Utils/Repetier.hpp
    Utils/Serial.cpp
    Utils/Serial.hpp
    Utils/SerialMessage.hpp
    Utils/SerialMessageType.hpp
    Utils/SimplyPrint.cpp
    Utils/SimplyPrint.hpp
    Utils/SnapLogClient.cpp
    Utils/SnapLogClient.hpp
    Utils/TCPConsole.cpp
    Utils/TCPConsole.hpp
    Utils/TimeSyncManager.cpp
    Utils/TimeSyncManager.hpp
    Utils/TimeoutMap.hpp
    Utils/UndoRedo.cpp
    Utils/UndoRedo.hpp
    Utils/WebSocketClient.hpp
    Utils/WxFontUtils.cpp
    Utils/WxFontUtils.hpp
    Utils/bambu_networking.hpp
    Utils/json_diff.cpp
    Utils/json_diff.hpp
    Utils/minilzo_extension.cpp
    Utils/minilzo_extension.hpp
)

add_subdirectory(GUI/DeviceTab)

if (WIN32)
    list(APPEND SLIC3R_GUI_SOURCES
            GUI/dark_mode/dark_mode.hpp
            GUI/dark_mode/IatHook.hpp
            GUI/dark_mode/UAHMenuBar.hpp
            GUI/dark_mode.hpp
            GUI/dark_mode.cpp
            Utils/WindowsSoftUpdate.cpp
            Utils/WindowsSoftUpdate.hpp
        )
endif ()

if (APPLE)
    list(APPEND SLIC3R_GUI_SOURCES
            Utils/MacUninstallWatcher.cpp
            Utils/MacUninstallWatcher.hpp
            Utils/SparkleUpdater.mm
            Utils/SparkleUpdater.hpp
            Utils/RetinaHelperImpl.mm
            Utils/MacDarkMode.mm
            GUI/RemovableDriveManagerMM.mm
            GUI/RemovableDriveManagerMM.h
            GUI/Mouse3DHandlerMac.mm
            GUI/InstanceCheckMac.mm
            GUI/InstanceCheckMac.h
            GUI/GUI_UtilsMac.mm
            GUI/wxMediaCtrl2.mm
            GUI/wxMediaCtrl2.h
        )
    FIND_LIBRARY(DISKARBITRATION_LIBRARY DiskArbitration)
    set(SPARKLE_ROOT "${CMAKE_SOURCE_DIR}/deps/Sparkle" CACHE PATH "Official prebuilt Sparkle root")
    set(SPARKLE_FRAMEWORK "${SPARKLE_ROOT}/Sparkle.framework")
    if (NOT EXISTS "${SPARKLE_FRAMEWORK}")
        message(FATAL_ERROR "Official Sparkle.framework not found at ${SPARKLE_FRAMEWORK}. See deps/Sparkle/README.md")
    endif ()
else ()
    list(APPEND SLIC3R_GUI_SOURCES
            GUI/wxMediaCtrl2.cpp
            GUI/wxMediaCtrl2.h
        )
endif ()

if (UNIX AND NOT APPLE)
    list(APPEND SLIC3R_GUI_SOURCES
        GUI/Printer/gstbambusrc.c
    )
endif ()

set(ORCA_UPDATER_SIG_KEY_B64 "${ORCA_UPDATER_SIG_KEY}")
string(STRIP "${ORCA_UPDATER_SIG_KEY_B64}" ORCA_UPDATER_SIG_KEY_B64)
string(REPLACE "\n" "" ORCA_UPDATER_SIG_KEY_B64 "${ORCA_UPDATER_SIG_KEY_B64}")
string(REPLACE "\r" "" ORCA_UPDATER_SIG_KEY_B64 "${ORCA_UPDATER_SIG_KEY_B64}")
string(REPLACE "\t" "" ORCA_UPDATER_SIG_KEY_B64 "${ORCA_UPDATER_SIG_KEY_B64}")
string(REPLACE " "  "" ORCA_UPDATER_SIG_KEY_B64 "${ORCA_UPDATER_SIG_KEY_B64}")

set(ORCA_UPDATER_SIG_KEY_AVAILABLE 0)
if(ORCA_UPDATER_SIG_KEY_B64)
    set(ORCA_UPDATER_SIG_KEY_AVAILABLE 1)
endif()

if(WIN32 AND SLIC3R_WIDGET_INSPECTOR)
    list(APPEND SLIC3R_GUI_SOURCES GUI/WidgetInspector.cpp GUI/WidgetInspector.hpp)
endif()

configure_file(${CMAKE_CURRENT_SOURCE_DIR}/GeneratedConfig.hpp.in
               ${CMAKE_CURRENT_BINARY_DIR}/GeneratedConfig.hpp
               @ONLY)

# Render diagnostics: AO experiments, captures, benchmark and performance sampling. Disabled
# builds exclude the diagnostics implementation, experiment recipes and export modules; normal
# FS/CS rendering and the application itself are unaffected.
option(ORCA_ENABLE_RENDER_DIAGNOSTICS "Include render diagnostics (AO benchmark/capture/experiment tooling)" OFF)
if(ORCA_ENABLE_RENDER_DIAGNOSTICS)
    list(APPEND SLIC3R_GUI_SOURCES
        GUI/AO/Diagnostics/AOCaptureWriter.cpp
        GUI/AO/Diagnostics/AOCaptureWriter.hpp
        GUI/AO/Diagnostics/AODiagnosticsController.cpp
        GUI/AO/Diagnostics/AODiagnosticsController.hpp
        GUI/AO/Diagnostics/AOExperimentRunner.cpp
        GUI/AO/Diagnostics/AOExperimentRunner.hpp
        GUI/AO/Diagnostics/GLAOProfiler.cpp
        GUI/AO/Diagnostics/GLAOProfiler.hpp
        GUI/AO/Diagnostics/GLAOReadback.cpp
        GUI/AO/Diagnostics/GLAOReadback.hpp)
endif()

# Widget layer static library: the widgets the inspector covers plus their
# bitmap/color/i18n infrastructure. This is the enforced dependency boundary -
# files in this list must not include ../GUI_App.hpp, ../GUI.hpp,
# ../MainFrame.hpp or ../DeviceManager.hpp (guard command:
#   grep -l "include .. GUI_App.hpp>" <files in SLIC3R_WIDGETS_SOURCES>
#   must stay empty); the application exposes global
# look-and-feel state to the widgets through Widgets/UiAppearance.hpp
# instead. The standalone widget lab links this target.

# Apple Release keeps -g for dSYM/Sentry. One STATIC libslic3r_gui.a then trips
# Xcode libtool ArchiveWriter's 4GB memberOffset limit on Intel/universal
# x86_64. Split only on APPLE: Plater/GLCanvas/Tab call back into the rest of
# the GUI, so a second archive on Linux/GNU ld fails with undefined refs
# (static libs are not rescanned). Win/Linux keep a single STATIC archive.
set(SLIC3R_GUI_HAS_EXTRA FALSE)
if(APPLE)
    set(SLIC3R_GUI_EXTRA_SOURCES
        GUI/Plater.cpp
        GUI/Plater.hpp
        GUI/GLCanvas3D.cpp
        GUI/GLCanvas3D.hpp
        GUI/Tab.cpp
        GUI/Tab.hpp
        GUI/TextureImportDialog.cpp
        GUI/TextureImportDialog.hpp
    )
    list(REMOVE_ITEM SLIC3R_GUI_SOURCES ${SLIC3R_GUI_EXTRA_SOURCES})
    add_library(libslic3r_gui_extra STATIC ${SLIC3R_GUI_EXTRA_SOURCES})
    set(SLIC3R_GUI_HAS_EXTRA TRUE)
endif()
add_library(libslic3r_gui STATIC ${SLIC3R_GUI_SOURCES})
if(WIN32 AND SLIC3R_WIDGET_INSPECTOR)
    target_compile_definitions(libslic3r_gui PRIVATE ORCA_WIDGET_INSPECTOR)
    if(SLIC3R_GUI_HAS_EXTRA)
        target_compile_definitions(libslic3r_gui_extra PRIVATE ORCA_WIDGET_INSPECTOR)
    endif()
endif()
if(ORCA_ENABLE_RENDER_DIAGNOSTICS)
    target_compile_definitions(libslic3r_gui PUBLIC ORCA_RENDER_DIAGNOSTICS=1)
    if(SLIC3R_GUI_HAS_EXTRA)
        target_compile_definitions(libslic3r_gui_extra PUBLIC ORCA_RENDER_DIAGNOSTICS=1)
    endif()
else()
    target_compile_definitions(libslic3r_gui PUBLIC ORCA_RENDER_DIAGNOSTICS=0)
    if(SLIC3R_GUI_HAS_EXTRA)
        target_compile_definitions(libslic3r_gui_extra PUBLIC ORCA_RENDER_DIAGNOSTICS=0)
    endif()
endif()

snapmaker_orca_apply_snaplog_definitions(libslic3r_gui)
target_include_directories(libslic3r_gui PRIVATE Utils ${CMAKE_CURRENT_BINARY_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/..)
target_link_libraries(libslic3r_gui paho-mqttpp3-static)
target_include_directories(libslic3r_gui PRIVATE ${PAHO_MQTT_CPP_PATH}/include)
target_include_directories(libslic3r_gui PRIVATE ${PAHO_MQTT_C_PATH}/src)
if(SLIC3R_GUI_HAS_EXTRA)
    snapmaker_orca_apply_snaplog_definitions(libslic3r_gui_extra)
    target_include_directories(libslic3r_gui_extra PRIVATE Utils ${CMAKE_CURRENT_BINARY_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/..)
    target_include_directories(libslic3r_gui_extra PRIVATE ${PAHO_MQTT_CPP_PATH}/include)
    target_include_directories(libslic3r_gui_extra PRIVATE ${PAHO_MQTT_C_PATH}/src)
endif()

if (WIN32)
    target_include_directories(libslic3r_gui SYSTEM PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../../deps/WebView2/include)
    target_link_libraries(libslic3r_gui Advapi32)
endif()

if(SLIC3R_GUI_HAS_EXTRA)
    source_group(TREE ${CMAKE_CURRENT_SOURCE_DIR} FILES ${SLIC3R_GUI_SOURCES} ${SLIC3R_GUI_EXTRA_SOURCES})
    encoding_check(libslic3r_gui_extra)
else()
    source_group(TREE ${CMAKE_CURRENT_SOURCE_DIR} FILES ${SLIC3R_GUI_SOURCES})
endif()
encoding_check(libslic3r_gui)

find_package(libnoise REQUIRED)
if(SLIC3R_GUI_HAS_EXTRA)
    # Compile-time usage requirements for the split TUs; final Apple link can
    # still resolve gui<->extra cycles that GNU ld rejects.
    target_link_libraries(libslic3r_gui_extra libslic3r cereal::cereal imgui imguizmo minilzo GLEW::GLEW OpenGL::GL hidapi ${wxWidgets_LIBRARIES} glfw libcurl OpenSSL::SSL OpenSSL::Crypto noise::noise nanosvg)
    target_link_libraries(libslic3r_gui libslic3r_gui_extra libslic3r cereal::cereal imgui imguizmo minilzo GLEW::GLEW OpenGL::GL hidapi ${wxWidgets_LIBRARIES} glfw libcurl OpenSSL::SSL OpenSSL::Crypto noise::noise nanosvg)
else()
    target_link_libraries(libslic3r_gui libslic3r cereal::cereal imgui imguizmo minilzo GLEW::GLEW OpenGL::GL hidapi ${wxWidgets_LIBRARIES} glfw libcurl OpenSSL::SSL OpenSSL::Crypto noise::noise nanosvg)
endif()

# Root fix for the L3 layer: app-layer symbols referenced by the GUI library
# (sentryReportLog / common::get_flutter_version / common::get_profile_version /
# CBaseException::set_log_folder / bury-point state) are closed over by
# app_common, making this library's symbol closure self-contained (no reverse
# dependency on the app exe/DLL or consumer stub files).
# Note: all target_link_libraries calls on this target use the plain
# signature; CMake requires one consistent signature per target, so the
# PRIVATE keyword must not be used here (otherwise a "plain signature has
# already been used" configure error occurs). Plain is semantically
# equivalent to PUBLIC - app_common's usage requirements (src/ header path,
# Win32 system libs) propagate through this link statement to this target's
# own compilation and to downstream consumers, satisfying resolution of the
# "app_common/..." headers.
if(SLIC3R_GUI_HAS_EXTRA)
    target_link_libraries(libslic3r_gui_extra app_common)
    target_link_libraries(libslic3r_gui_extra libslic3r_widgets)
endif()
target_link_libraries(libslic3r_gui app_common)
target_link_libraries(libslic3r_gui libslic3r_widgets)

if (MSVC)
    target_link_libraries(libslic3r_gui Setupapi.lib)
elseif (CMAKE_SYSTEM_NAME STREQUAL "Linux")
    FIND_LIBRARY(WAYLAND_SERVER_LIBRARIES NAMES wayland-server)
    FIND_LIBRARY(WAYLAND_EGL_LIBRARIES    NAMES wayland-egl)
    FIND_LIBRARY(WAYLAND_CLIENT_LIBRARIES NAMES wayland-client)
    find_package(CURL REQUIRED)
    target_link_libraries(libslic3r_gui
        OpenGL::EGL
        ${DBUS_LIBRARIES}
        ${WAYLAND_SERVER_LIBRARIES}
        ${WAYLAND_EGL_LIBRARIES}
        ${WAYLAND_CLIENT_LIBRARIES}
        ${CURL_LIBRARIES}
    )
elseif (APPLE)
    target_link_libraries(libslic3r_gui ${DISKARBITRATION_LIBRARY} "-framework Security")
    if (DEFINED SPARKLE_ROOT)
        # Compile against the official prebuilt headers; the executable links the framework.
        target_compile_options(libslic3r_gui PRIVATE "-F${SPARKLE_ROOT}")
    endif ()
endif()

if (SLIC3R_STATIC)
    # FIXME: This was previously exported by wx-config but the wxWidgets
    # cmake build forgets this and the build fails in debug mode (or on raspberry release)
    target_compile_definitions(libslic3r_gui PUBLIC -DwxDEBUG_LEVEL=0)
    if(SLIC3R_GUI_HAS_EXTRA)
        target_compile_definitions(libslic3r_gui_extra PUBLIC -DwxDEBUG_LEVEL=0)
    endif()
    target_compile_definitions(libslic3r_widgets PUBLIC -DwxDEBUG_LEVEL=0)
endif()

if (SPNAV_LIB)
    target_link_libraries(libslic3r_gui ${SPNAV_LIB})
endif()

if (SLIC3R_STATIC AND NOT SLIC3R_STATIC_EXCLUDE_CURL AND UNIX AND NOT APPLE)
    target_compile_definitions(libslic3r_gui PRIVATE OPENSSL_CERT_OVERRIDE)
endif ()

if (SLIC3R_PCH AND NOT SLIC3R_SYNTAXONLY)
    add_precompiled_header(libslic3r_gui pchheader.hpp FORCEINCLUDE)
    if(SLIC3R_GUI_HAS_EXTRA)
        add_precompiled_header(libslic3r_gui_extra pchheader.hpp FORCEINCLUDE)
    endif()
endif ()

# We need to implement some hacks for wxWidgets and touch the underlying GTK
# layer and sub-libraries. This forces us to use the include locations and
# link these libraries.
if (UNIX AND NOT APPLE)
    find_package(PkgConfig REQUIRED)
    find_package(GTK${SLIC3R_GTK} REQUIRED)
    pkg_check_modules(LIBSECRET REQUIRED libsecret-1)
    if (FLATPAK)
        # I don't know why this is needed, but for whatever reason slic3r isn't
        # linking to X11 and webkit2gtk. force it.
        find_package(X11 REQUIRED)
        find_package(PkgConfig REQUIRED)
        pkg_check_modules(webkit2gtk REQUIRED webkit2gtk-4.1)
        target_link_libraries (libslic3r_gui ${X11_LIBRARIES} ${webkit2gtk_LIBRARIES})
    endif()
    target_include_directories(libslic3r_gui SYSTEM PRIVATE ${GTK${SLIC3R_GTK}_INCLUDE_DIRS} ${LIBSECRET_INCLUDE_DIRS})
    target_link_libraries(libslic3r_gui ${GTK${SLIC3R_GTK}_LIBRARIES} fontconfig ${LIBSECRET_LIBRARIES})


    # We add GStreamer for bambu:/// support.
    pkg_check_modules(GSTREAMER REQUIRED gstreamer-1.0)
    pkg_check_modules(GST_BASE REQUIRED gstreamer-base-1.0)
    target_link_libraries(libslic3r_gui ${GSTREAMER_LIBRARIES} ${GST_BASE_LIBRARIES})
    target_include_directories(libslic3r_gui SYSTEM PRIVATE ${GSTREAMER_INCLUDE_DIRS} ${GST_BASE_INCLUDE_DIRS})
endif ()

# Add a definition so that we can tell we are compiling slic3r.
target_compile_definitions(libslic3r_gui PRIVATE SLIC3R_CURRENTLY_COMPILING_GUI_MODULE)
if(SLIC3R_GUI_HAS_EXTRA)
    target_compile_definitions(libslic3r_gui_extra PRIVATE SLIC3R_CURRENTLY_COMPILING_GUI_MODULE)
endif()

# Sentry crash reporting integration
if (SLIC3R_SENTRY)
    target_compile_definitions(libslic3r_gui PUBLIC SLIC3R_SENTRY)
    target_link_libraries(libslic3r_gui sentry::sentry)
    if(SLIC3R_GUI_HAS_EXTRA)
        target_compile_definitions(libslic3r_gui_extra PUBLIC SLIC3R_SENTRY)
        target_link_libraries(libslic3r_gui_extra sentry::sentry)
    endif()
endif()
