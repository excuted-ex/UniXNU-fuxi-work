#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Derive V57AP CMCapture.framework/V57 hardware-capability overlay plists at build time
from the read-only IPSW OS volume for Xiaomi 13 (fuxi, SM8550).

Zero proprietary Apple plists are committed to this repository; every modified file is
deterministically transformed from the mounted IPSW OS root alongside a freshly authored
BringupDefaultOverrides.plist (read natively by CMCaptureGestalt via
AVFCaptureBringupDefaultOverrides).

Hardware-grounded scope (strictly disabling ONLY capabilities whose required Apple silicon
hardware is physically absent on SM8550, verified against V57AP 24A446 CMCapture /
AVFCapture / CameraUI disassembly and /System/Library/ImagingNetworks/):
  - Apple Neural Engine (H11ANEIn / MGGetBoolAnswer("HasAppleNeuralEngine") == 0):
      * SmartStyle (anst_refiner* / BWInferenceTypeVMRefiner 0x76 -> hard -31701)
      * Realtime FSDNet stereo depth (BWFSDNet 0x6c -> hard -31701)
      * PersonSemantics / SemanticRendering (personsemantics-preview*.H18.E5 -> hard -31701)
      * LearnedMatting / LearnedNR / LearnedHRNR / LearnedFusion (H18.E5)
      * DeepFusion / DeepZoom / DeferredProcessing / RawNightMode (H18.E5)
      * LensSmudgeDetection (smudgenet-v1.H18.E5) & SmartCamera (smartcam_5_2_0.H18.E5)
      * Portrait & Cinematic Video ANE depth/matting pipelines
  - Apple M2M / SoftISP host-GPU RAW demosaic (AppleM2ScalerCSC _m2mController is physically
      absent on SM8550 -> PyramidStageV4.m:868 err=-73339 / BWGraph.m:1397 err=-666; SM8550
      runs pure-hardware Titan 780 IFE780+IPE680+BPS680 ISP YUV output instead of Apple SoftISP).
  - Pearl / TrueDepth IR projector (physically absent on Xiaomi 13 SM8550).

Non-ANE GPU/ISP/VPU capabilities are explicitly preserved:
  - BWNRFProcessorController (stillImageNoiseReductionAndFusionScheme=5, NRFParameters v4)
  - MattingParameters.Version=2 (asserted >= 2 by FigCapturePhotonicEngineSinkPipeline)
  - Wide / UltraWide / DualWide / Front cameras, Photo, Video (720p/1080p/4K), Slo-Mo,
    Pano, Live Photo, Flash, HEVC, SmartHDR, AutoFocus, FaceTracking, WideColor, OIS, EIS.

--tele-output stages a second overlay with the rear telephoto as a third camera (Back Telephoto, Back Dual and Back
Triple Camera). XNU mounts it instead of the first one when the boot argument h16-plat=0x61 selects the ISP platform
with a telephoto channel. Its entries come from the same iOS build: the iPhone 17 Pro (V53, telephoto sensor 0x0973)
for the devices and the tuning, the iPhone 15 Pro (D83, 3x telephoto with one 12 MP readout) for the zoom steps, the
switch-over rules and the sensor limits. Lens data are those of the Xiaomi 13 sensor modules.

--camera-calibration DIR takes the magnification of the lenses from the factory calibration of one phone
(com.xiaomi.dcal.wu.bin and com.xiaomi.dcal.wt3.bin of its persist partition). The staged overlay then belongs to that
phone. With --patch-session IN OUT only the AVCaptureSession.plist of an overlay is rewritten; the result goes to
/private/var/ngpu/cmcapture-tele or cmcapture-v57 of the phone and never to the repository.
"""
import argparse
from collections import Counter
import copy
import hashlib
import json
from pathlib import Path
import plistlib
import shutil
import struct
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))
import ipsw_remote

# Keys consumed by CMCaptureGestalt (V57AP 24A446 0x1b077b204 -> 0x1b08c6eb0 -> 0x1b08c70a0)
# from /System/Library/PrivateFrameworks/CMCapture.framework/V57/BringupDefaultOverrides.plist
# under the top-level dictionary "AVFCaptureBringupDefaultOverrides".
# Every entry below overrides a V57AP default of 1 (or non-zero max FPS) to 0 strictly
# because SM8550 lacks Apple Neural Engine (H11ANEIn), Pearl/TrueDepth IR hardware, or data the driver would have to supply.
BRINGUP_DEFAULT_OVERRIDES: dict[str, int] = {
    # Apple Neural Engine physically absent on SM8550 (MGGetBoolAnswer("HasAppleNeuralEngine") == 0)
    'CMGQHasAppleNeuralEngine': 0,

    # SmartStyle (anst_refiner256x256-v2 -> BWInferenceTypeVMRefiner 0x76 hard -31701 without ANE)
    'AVGQGYSWMQKMTMQOUYQ2AKUCKEN6AA': 0,  # CAMCaptureCapabilities.smartStylesSupported (V57 int=1)
    'CMGQDeviceSupportsSemanticStyles': 0,

    # Lens Smudge Detection (smudgenet-v1.H18.E5 ANE-only bundle)
    'AVGQCACKZRYIKJ5BE2QI3FAY65ZYJA': 0,  # CAMCaptureCapabilities.isSmudgeDetectionSupported

    # Deferred / DeepFusion ANE still pipelines (also lowers maxSupportedPhotoQualityPrioritization 3 -> 1)
    'CMGQDeviceSupportsCameraDeferredProcessing': 0,
    'CMGQDeviceSupportsDeferredPortraitRendering': 0,
    'CMGQDeviceSupportsDepthWithDeepFusion': 0,

    # Pearl / TrueDepth IR projector physically absent on Xiaomi 13 SM8550
    'CMGQPearlCameraCapability': 0,

    # Portrait & Auto-Suggest depth/matting (BWFSDNet 0x6c / BWPersonSemantics 0x68/0x74 hard -31701)
    'CMGQRearFacingCameraSupportsPortraitAutoSuggest': 0,
    'CMGQFrontFacingCameraSupportsPortraitAutoSuggest': 0,
    'CMGQRearFacingCameraPortraitModeCapability': 0,
    'CMGQDeviceSupportsWideBravoPortrait': 0,
    'CMGQRearFacingCameraStageLightPortraitCaptureCapability': 0,
    'CMGQFrontFacingCameraPortraitModeCapability': 0,
    'CMGQDeviceSupportsFrontPortrait': 0,
    'CMGQFrontFacingCameraSingleCameraPortrait': 0,
    'CMGQFrontFacingCameraStageLightPortraitCaptureCapability': 0,
    'CMGQDeviceSupportsStageLightPortraitPreview': 0,
    'CMGQDeviceSupportsStudioLightPortraitPreview': 0,
    'CMGQDeviceSupportsPortraitLightEffectFilters': 0,
    'CMGQDeviceSupportsPortraitIntensityAdjustments': 0,

    # Cinematic Video real-time ANE depth pipeline
    'CMGQDeviceSupportsCinematicVideo': 0,
    'AVGQ3FYMJTRW4LUXTNAFCC6XVFTDHA': 0,  # CAMCaptureCapabilities.cinematic4KSupported
    'CMGQRearFacingCameraSupportsCinematicVideo': 0,
    'CMGQRearFacingCameraSupportsCinematicVideo4K': 0,
    'CMGQFrontFacingCameraSupportsCinematicVideo': 0,
    'CMGQFrontFacingCameraSupportsCinematicVideo4K': 0,
    'CMGQRearFacingCameraCinematicVideoMaxFPS': 0,
    'CMGQFrontFacingCameraCinematicVideoMaxFPS': 0,

    # Spatial photos and videos combine the wide and the ultra wide camera with their factory calibrated distance and
    # orientation. The driver has no such calibration and reports an identity matrix (0x7005).
    'AVGQMZMLNHBX4MFF5QD4PJWZFEVCEI': 0,  # CAMCaptureCapabilities.spatialModeSupported
    'AVGQBWQSOG5QWWG276TG2HH4RGJZDA': 0,
}

# package/fuxi-camera-caps.m applies the same entries to the capability table CameraUI reads (AVGestalt in AVFCapture,
# same names after the four-letter prefix). These entries stay at the V57 value there, because CameraUI derives
# features from them that this board has.
INTERFACE_KEEPS_DEFAULT: tuple[str, ...] = (
    'CMGQHasAppleNeuralEngine',  # Live Text in the viewfinder and document scanning
    'CMGQDeviceSupportsCameraDeferredProcessing',  # photos ask for the highest quality instead of the balanced one
    'CMGQPearlCameraCapability',  # the device front photos are taken with
    'CMGQRearFacingCameraCinematicVideoMaxFPS',  # read only with cinematic video
    'CMGQFrontFacingCameraCinematicVideoMaxFPS',
)

# ANE-only / Pearl-depth format and device boolean flags inside AVCaptureSession.plist
# and Front*-DeviceInfoBase.plist. Only toggled to False when already present as bool True.
ANE_FORMAT_BOOL_KEYS: frozenset[str] = frozenset({
    'SmartStyleRenderingSupported',
    'SemanticRenderingSupported',
    'DeepFusionSupported',
    'DeepZoomSupported',
    'LearnedNRSupported',
    'LearnedHRNRSupported',
    'LearnedFusionSupported',
    'DeferredPhotoProcessingSupported',
    'PortraitAutoSuggestSupported',
    'CinematicVideoSupported',
    'DigitalFlashRawNightModeSupported',
    'StagePreviewRenderingSupported',
    'StudioAndContourPreviewRenderingSupported',
    'ZeroShutterLagWithDepthSupported',
    'ConfigureForDepthDataDelivery',
    # Apple M2M / SoftISP RAW demosaic (AppleM2ScalerCSC absent on SM8550; pure Titan 780 HW ISP YUV used)
    'SWFRSupported',
    'ConfigureForSoftISPSupport',
    'SushiRawSupported',
    'TemporalNoiseReductionRawEnabled',
    # Audio Mix separates speech with a neural network; its BNNS graph does not load here and
    # AudioRemixSessionManager then crashes cameracaptured when a video session starts.
    'cinematicAudioCaptureSupported',
    'VideoGreenGhostMitigationSupported',
    # Intelligent distortion correction needs the ANE face and person networks. With it enabled, step 15 of
    # BWPhotonicEngineNodeResourceCoordinator fails and no photo is processed.
    'IntelligentDistortionCorrectionSupported',
    'VideoGreenGhostMitigationUsesLightSourceMaskAndKeypointDescriptorData',
    # Tone stabilization of videos needs the local tone curves of every frame (LTMLookUpTables), which only the Apple
    # ISP reports. Without them the stabilizer drops each frame and no video track is written. Apple uses this value
    # for its 120 fps formats.
    'VideoSTFSupported',
    # The gain map of an HDR photo is computed from local tone curves for HDR (LTMLookUpTables_HLG), which NRFV4 derives
    # from an underexposed frame of the burst. Every frame of the burst has the same exposure here, and without the
    # curves NRFV4 fails the whole photo (GainMapStageV4.m:836). With this value photos are SDR. Apple uses it for
    # 1920x1440-422-10Bit.
    'GainMapSupported',
    # Spatial photos and videos, see BRINGUP_DEFAULT_OVERRIDES.
    'StereoPhotoCaptureSupported',
    'StereoVideoCaptureSupported',
})

# Integer feature versions whose input comes from Apple hardware. Green ghost mitigation reads the keypoint
# descriptors the Apple ISP writes into its own buffer pool (CISP_POOL_DESGENFL2FEATURES).
ZERO_VERSION_KEYS: frozenset[str] = frozenset({
    'GreenGhostMitigationVersion',
    'ConfigureForGreenGhostMitigationVersion',
})

# CommonSettings keys in AVCaptureSession.plist that require ANE H18.E5, AppleM2ScalerCSC SoftISP, or Pearl IR.
COMMON_SETTINGS_OVERRIDES: dict[str, object] = {
    'LensSmudgeDetectionSupported': False,
    'SmartStyleRenderingVersion': 0,
    'SemanticRenderingVersion': 0,
    'realtimeFSDNetSupported': False,
    'smartCameraSupported': False,
    'SubjectRelightingPreviewVersion': 0,
    'SupportedSemanticSegmentationMatteURNs': [],
    'RGBIRStereoFusionThresholdsEnabled': False,
    'softISPSupported': False,
    'SWFRVersion': 0,
}

# CameraSetup.plist TuningParameters.Common ANE-only E5 inference version blocks to zero.
# CRITICAL: Never touch MattingParameters (asserted >= 2 in FigCapturePhotonicEngineSinkPipeline)
# or NRFParameters (Metal GPU BWNRFProcessorController).
CAMERA_SETUP_ZERO_VERSION_BLOCKS: tuple[str, ...] = (
    'PersonSemantics',
    'LearnedMattingParameters',
    'DeepFusion',
    'DeepZoomParameters',
)

# ---- Rear telephoto ----
CMCAPTURE = '/System/Library/PrivateFrameworks/CMCapture.framework'
# Official iOS 27.0.1 (24A446) images of two iPhones with a telephoto, with the SHA-256 of every file that is read.
TELE_SOURCES: dict[str, tuple[str, dict[str, str]]] = {
    'V53': ('https://updates.cdn-apple.com/2026FallFCS/8451c50e-8b6f-4f5c-94c2-81469528464e/'
            'iPhone18,1_27.0.1_24A446_Restore.ipsw', {
                'AVCaptureSession.plist': '3788a5a8c369001fc723d9132592932c8f092bd2f97b5d5e07651256bdfe5230',
                'CameraSetup.plist': '670a389d3402d51d1d6eaa2eb12e24165f947c0fafc42a9cea0f6d735ea0d446',
                'BackTele-IQTuning.plist': '8971a81031fb2ee09495dd964a5467fe6cb50176d1ff288dad180f47be9e5097',
                'BackTele-ModuleConfig.plist': '4742ca7c2fd64feb61d7dcbe6ab4be52bea7f34228b57ae2fde59e182312d700',
                'BackTele-SDOFRenderingParameters.plist':
                    'f4a2e9cec55a9c4945fc3072c67b60a63183398f5215fce28b9c3d16a74b4677',
            }),
    'D83': ('https://updates.cdn-apple.com/2026FallFCS/2397fb0d-078f-4671-a0ad-d589b3cf1288/'
            'iPhone16,1_27.0.1_24A446_Restore.ipsw', {
                'AVCaptureSession.plist': '8eb26afb85f86c6cd6b2f690989aa6b25fe73b28ec34b5b5c41ebc075be72b41',
            }),
}
TELE_FILES: tuple[str, ...] = ('BackTele-IQTuning.plist', 'BackTele-ModuleConfig.plist',
                               'BackTele-SDOFRenderingParameters.plist')
TELE_DEVICES: tuple[str, ...] = ('Back Telephoto Camera', 'Back Dual Camera', 'Back Triple Camera')
TELE_SENSOR_ID = '0x0973'

# com.qti.sensormodule.fuxi_{ofilm_ov13b10_ultra,semco_imx800_wide,semco_s5k3k1_tele}.bin: focal length in mm, and the
# width in mm of the 4:3 readout (4000 px of 1.12 um, 8192 px of 1.0 um, 3648 px of 1.0 um).
FUXI_LENSES: dict[str, tuple[float, float]] = {
    'PortTypeBackSuperWide': (1.906, 4.480),
    'PortTypeBack': (5.43, 8.192),
    'PortTypeBackTelephoto': (7.06, 3.648),
}
FUXI_TELE_MINIMUM_FOCUS_MM = 500  # minFocusDistance of the telephoto module

# CMCaptureGestalt values of the D83 (table 0x1e12308a0 of CMCapture) that differ from V57 because of the telephoto.
# The focal length is the 35 mm equivalent Xiaomi gives for this camera. The 4K frame rates of the Bravo cameras stay
# unset: the S5K3K1 reads 3648 pixels per line, so 4K60 runs on the wide pair.
TELE_GESTALT: dict[str, int | float] = {
    'CMGQRearFacingTelephotoCameraCapability': 1,
    'CMGQDeviceSupportsBravoCamera': 1,
    'CMGQWideCameraToTelephotoCameraRelativeZoomFactor': 3.0,
    'CMGQAggregateDevicePhotoZoomFactor': 3000,
    'CMGQAggregateDeviceVideoZoomFactor': 1800,
    'CMGQRearFacingTeleCameraFocalLengthIn35mm': 75,
    'CMGQSuperBravoCameraVideoCapture1080pMaxFPS': 60,
}

FRONT_DEVICE_INFO_FILES: tuple[str, ...] = (
    'FrontUltraWideCamera-DeviceInfoBase.plist',
    'FrontVirtualCamera-DeviceInfoBase.plist',
    'FrontVirtualTrueDepthCamera-DeviceInfoBase.plist',
)


def _transform_device_tree(obj, stats: dict[str, int]) -> None:
    """Recursively disable ANE/depth-only capability flags in AVCaptureDevice / DeviceInfoBase dicts."""
    if isinstance(obj, dict):
        if 'FSDNetCompanionFormat' in obj:
            del obj['FSDNetCompanionFormat']
            stats['removed_fsdnet_companion'] = stats.get('removed_fsdnet_companion', 0) + 1
        if 'SupportedDepthDataFormats' in obj and isinstance(obj['SupportedDepthDataFormats'], list):
            if obj['SupportedDepthDataFormats']:
                obj['SupportedDepthDataFormats'] = []
                stats['cleared_depth_formats'] = stats.get('cleared_depth_formats', 0) + 1
        if 'DepthDataFormats' in obj and isinstance(obj['DepthDataFormats'], dict):
            dcommon = obj['DepthDataFormats'].get('Common')
            if isinstance(dcommon, dict) and dcommon.get('DepthSupported') is True:
                dcommon['DepthSupported'] = False
                stats['disabled_depth_common'] = stats.get('disabled_depth_common', 0) + 1
        for k, v in list(obj.items()):
            if k in ZERO_VERSION_KEYS and isinstance(v, int) and not isinstance(v, bool) and v != 0:
                obj[k] = 0
                stats['zeroed_versions'] = stats.get('zeroed_versions', 0) + 1
            elif k in ANE_FORMAT_BOOL_KEYS and v is True:
                obj[k] = False
                stats['disabled_bools'] = stats.get('disabled_bools', 0) + 1
            else:
                _transform_device_tree(v, stats)
    elif isinstance(obj, list):
        for item in obj:
            _transform_device_tree(item, stats)


def transform_avcapture_session(data: dict) -> tuple[dict, dict[str, int]]:
    out = copy.deepcopy(data)
    stats: dict[str, int] = {}

    common = out.get('AVCaptureDeviceCommonSettings')
    if not isinstance(common, dict):
        raise ValueError('AVCaptureSession.plist missing AVCaptureDeviceCommonSettings dict')

    for key, val in COMMON_SETTINGS_OVERRIDES.items():
        if key in common and common[key] != val:
            common[key] = copy.deepcopy(val)
            stats['common_overrides'] = stats.get('common_overrides', 0) + 1

    ddcfg = common.get('DepthDataDeliveryConfigurations')
    if isinstance(ddcfg, dict) and ddcfg.get('DeepFusionSupported') is True:
        ddcfg['DeepFusionSupported'] = False
        stats['common_overrides'] = stats.get('common_overrides', 0) + 1

    # Verify pure-HW ISP path: Apple SoftISP/SWFR disabled while HEVC/pipelining remain intact.
    if common.get('SWFRVersion') != 0 or common.get('softISPSupported') is not False:
        raise ValueError('Apple SoftISP/SWFR settings unexpectedly left enabled on SM8550')

    devices = out.get('AVCaptureDevices')
    if not isinstance(devices, list):
        raise ValueError('AVCaptureSession.plist missing AVCaptureDevices list')
    _transform_device_tree(devices, stats)
    return out, stats


def fuxi_zoom_factors(ports: list[str]) -> dict[str, float]:
    """Magnification of the lenses relative to the widest one of the device."""
    scale = {p: focal / width for p, (focal, width) in FUXI_LENSES.items()}
    base = min(scale[p] for p in ports)
    return {p: round(scale[p] / base, 4) for p in ports}


def decode_calibration(blob: bytes) -> bytes:
    """The 4096 byte block of a dual camera calibration file. It is XORed with a key of 256 bytes; most of the block is
    zero, so the most frequent byte of every column is the key."""
    for start in range(min(64, len(blob) - 4095)):
        block = blob[start:start + 4096]
        key = bytes(Counter(block[i::256]).most_common(1)[0][0] for i in range(256))
        plain = bytes(b ^ key[i % 256] for i, b in enumerate(block))
        if plain.startswith(b'Xiaomi\0'):
            return plain
    raise ValueError('no dual camera calibration in the file')


def calibrated_zoom_factors(directory: Path) -> dict[str, float]:
    """Magnification relative to the ultra wide: ratio of the focal lengths, all counted in images of 2000 x 1500 pixels
    that hold the whole 4:3 readout. The first camera of the pairs is the wide (wu) and the telephoto (wt3)."""
    focal = {}
    for pair in ('wu', 'wt3'):
        plain = decode_calibration((directory / f'com.xiaomi.dcal.{pair}.bin').read_bytes())
        if struct.unpack_from('<2H', plain, 0xE9) != (2000, 1500):
            raise ValueError(f'{pair}: unexpected image size')
        focal[pair] = struct.unpack_from('<d', plain, 0xED)[0] / struct.unpack_from('<d', plain, 0x115)[0]
    factors = {'PortTypeBackSuperWide': 1.0, 'PortTypeBack': focal['wu'],
               'PortTypeBackTelephoto': focal['wu'] * focal['wt3']}
    for port, nominal in fuxi_zoom_factors(list(FUXI_LENSES)).items():
        if abs(factors[port] / nominal - 1.0) > 0.08:
            raise ValueError(f'{port}: calibration and lens data differ by more than 8 percent')
    return factors


def lens_magnification(ports: list[str], calibration: Path | None) -> dict[str, float]:
    """synchronizedStreamsBaseZoomFactorOverrides of a device with these lenses: from the calibration of the phone, or
    from the data of the sensor modules without one."""
    if calibration is None:
        return fuxi_zoom_factors(ports)
    measured = calibrated_zoom_factors(calibration)
    base = min(measured[p] for p in ports)
    return {p: round(measured[p] / base, 4) for p in ports}


def set_dual_wide_magnification(data: dict, calibration: Path | None = None) -> dict:
    """The dual wide camera with the lenses of the Xiaomi 13. CMCapture crosses from one lens to the other at this
    magnification; both images have the same size there only with the value of the mounted lenses."""
    out = copy.deepcopy(data)
    dev = next(d for d in out['AVCaptureDevices'] if d['uniqueName'] == 'Back Dual Wide Camera')
    dev['synchronizedStreamsBaseZoomFactorOverrides'] = lens_magnification(
        list(dev['synchronizedStreamsBaseZoomFactorOverrides']), calibration)
    return out


def patch_session(source: Path, target: Path, calibration: Path) -> dict[str, dict[str, float]]:
    """The AVCaptureSession.plist of an overlay with the magnification of the lenses of one phone."""
    data = plistlib.loads(source.read_bytes())
    changed = {}
    for dev in data['AVCaptureDevices']:
        ports = dev.get('synchronizedStreamsBaseZoomFactorOverrides')
        if ports and set(ports) <= set(FUXI_LENSES):
            changed[dev['uniqueName']] = dev['synchronizedStreamsBaseZoomFactorOverrides'] = lens_magnification(
                list(ports), calibration)
    if not changed:
        raise SystemExit(f'{source}: no virtual rear camera')
    target.write_bytes(plistlib.dumps(data, fmt=plistlib.FMT_BINARY, sort_keys=False))
    return changed


def tele_devices(sources: dict[str, Path], calibration: Path | None = None) -> list[dict]:
    """The V53 devices with a telephoto, with the 3x parameters of the D83 and the lens data of the Xiaomi 13."""
    pro, three = ({d['uniqueName']: d for d in plistlib.loads((sources[k] / 'AVCaptureSession.plist').read_bytes())
                   ['AVCaptureDevices']} for k in ('V53', 'D83'))
    out = [copy.deepcopy(pro[name]) for name in TELE_DEVICES]
    tele, *virtual = out

    # V57 has no ProRes RAW or 4K120 formats, and records 1080p120 through Video-120.
    for dev in out:
        streams, formats = (dev['MultiStream'][k] for k in ('FigCaptureStreamFormats', 'AVCaptureDeviceFormats'))
        for name in [n for n in formats if 'ProResRaw' in n or n == 'UHD120']:
            del formats[name]
        for name in [n for n in streams if 'ProResRaw' in n or n in ('Video-120', 'Video-FES-120')]:
            del streams[name]

    for dev in out:
        dev['MultiStream']['AVCaptureDeviceFormats']['Common'].pop('PreviewStabilizationSupported', None)

    # One 12 MP readout: gain limits, exposure limits and photo sizes of the D83.
    limits = three['Back Telephoto Camera']['MultiStream']['AVCaptureDeviceFormats']
    formats = tele['MultiStream']['AVCaptureDeviceFormats']
    for name, fmt in formats.items():
        fmt.pop('QuadraSubPixelSwitchingParameters', None)
        for key in ('AEMaxGain', 'LowLightVideoAEMaxGain', 'VariableFrameRateVideoCaptureFromFWAEMaxGain',
                    'MaxIntegrationTimeOverride', 'HighResStillImageDimensions'):
            if key in fmt:
                fmt[key] = copy.deepcopy(limits[name][key])
    for key in ('SensorPowerConsumption', 'SpherePowerConsumption'):
        tele[key] = copy.deepcopy(three['Back Telephoto Camera'][key])
    del tele['SensorThermalLevelsByTemperature']
    tele['minimumFocusDistance'] = FUXI_TELE_MINIMUM_FOCUS_MM

    for dev in virtual:
        dev['MultiStream']['AVCaptureDeviceFormats'].pop('1080p30', None)  # spatial video in HLG, not a V57 feature
        ref = three[dev['uniqueName']]
        for key in ('synchronizedStreamsClientBaseZoomFactorsByPortType', 'synchronizedStreamsSwitchOverParameters',
                    'synchronizedStreamsSlaveFrameRates'):
            dev[key] = copy.deepcopy(ref[key])
        # The shift towards the next lens as a function of the zoom needs the calibrated position of every lens. The
        # devices of V57 do not use it.
        for key in ('parallaxMitigationBasedOnZoomFactorEnabled', 'minDistanceForBravoParallaxShift'):
            dev['synchronizedStreamsSwitchOverParameters'].pop(key, None)
        # As on the dual wide camera of V57: the sensors have no common exposure center, and the preview is shown
        # without electronic stabilization.
        dev['midFrameSynchronizationNotSupported'] = True
        dev['synchronizedStreamsBaseZoomFactorOverrides'] = lens_magnification(
            list(dev['synchronizedStreamsClientBaseZoomFactorsByPortType']), calibration)
    return out


def add_tele_session(data: dict, sources: dict[str, Path], calibration: Path | None = None) -> dict:
    out = copy.deepcopy(data)
    out['AVCaptureDevices'] += tele_devices(sources, calibration)
    return out


def add_tele_setup(data: dict, sources: dict[str, Path]) -> dict:
    out = copy.deepcopy(data)
    port = 'PortTypeBackTelephoto'
    tuning = plistlib.loads((sources['V53'] / 'CameraSetup.plist').read_bytes())['TuningParameters'][port]
    # The multiplier belongs to the iPhone lens; the driver reports the focal length of the Xiaomi module.
    tuning[TELE_SENSOR_ID].pop('ExifFocalLengthMultiplier')
    out['TuningParameters'][port] = tuning
    out['TuningParameters']['DefaultSensorIDs'][port] = TELE_SENSOR_ID
    return out


def fetch_tele_sources(cache: Path) -> dict[str, Path]:
    return {dev: ipsw_remote.fetch(url, {f'{CMCAPTURE}/{dev}/{name}': digest for name, digest in files.items()},
                                   cache / dev)
            for dev, (url, files) in TELE_SOURCES.items()}


def transform_device_info_base(data: dict) -> tuple[dict, dict[str, int]]:
    out = copy.deepcopy(data)
    stats: dict[str, int] = {}
    _transform_device_tree(out, stats)
    return out, stats


def transform_camera_setup(data: dict) -> tuple[dict, dict[str, int]]:
    out = copy.deepcopy(data)
    stats: dict[str, int] = {}

    tp = out.get('TuningParameters')
    common = tp.get('Common') if isinstance(tp, dict) else None
    if not isinstance(common, dict):
        raise ValueError('CameraSetup.plist missing TuningParameters.Common dict')

    for block in CAMERA_SETUP_ZERO_VERSION_BLOCKS:
        entry = common.get(block)
        if isinstance(entry, dict) and entry.get('Version', 0) != 0:
            entry['Version'] = 0
            stats['zeroed_versions'] = stats.get('zeroed_versions', 0) + 1

    # Guard critical non-ANE entries required by FigCapturePhotonicEngineSinkPipeline & BWNRFProcessorController.
    matting = common.get('MattingParameters')
    if not isinstance(matting, dict) or matting.get('Version', 0) < 2:
        raise ValueError('CameraSetup.plist MattingParameters.Version must remain >= 2')
    nrf = common.get('NRFParameters')
    if not isinstance(nrf, dict) or nrf.get('Version', 0) < 1:
        raise ValueError('CameraSetup.plist NRFParameters.Version must remain intact')

    return out, stats


def add_revision(out_v57: Path, files_report: dict[str, dict], use_plutil: bool) -> str:
    """Write one revision of the overlay content into every plist that keys the capture source cache.

    cameracaptured keeps the parsed devices in com.apple.cameracapture.volatile.plist and drops them only when
    the newest modification time of AVCaptureSession.plist and the *-DeviceInfoBase.plist files changes
    (CMCapture 0x1b05ab28c). The addon unpacker rewrites changed files only, at a time when the clock is not
    set yet, so an unchanged file with a later time would keep the old devices alive."""
    names = sorted(['AVCaptureSession.plist', *(p.name for p in out_v57.glob('*-DeviceInfoBase.plist'))])
    revision = hashlib.sha256(b''.join((out_v57 / n).read_bytes() for n in names)).hexdigest()[:16]
    for name in names:
        data = plistlib.loads((out_v57 / name).read_bytes())
        data['OverlayRevision'] = revision
        entry = files_report[name]
        entry['sha256'] = write_binary_plist(data, out_v57 / name, use_plutil=use_plutil)
        entry['bytes'] = (out_v57 / name).stat().st_size
        entry.pop('passthrough', None)
    return revision


def build_bringup_default_overrides(tele: bool = False) -> dict:
    return {'AVFCaptureBringupDefaultOverrides': {**BRINGUP_DEFAULT_OVERRIDES, **(TELE_GESTALT if tele else {})},
            'CameraInterfaceKeepsDefault': list(INTERFACE_KEEPS_DEFAULT)}


def write_binary_plist(data: dict, dest: Path, use_plutil: bool = True) -> str:
    dest.parent.mkdir(parents=True, exist_ok=True)
    if use_plutil and shutil.which('plutil'):
        dest.write_bytes(plistlib.dumps(data, fmt=plistlib.FMT_XML, sort_keys=False))
        subprocess.run(['plutil', '-convert', 'binary1', str(dest)], check=True)
    else:
        dest.write_bytes(plistlib.dumps(data, fmt=plistlib.FMT_BINARY, sort_keys=False))
    dest.chmod(0o644)
    raw = dest.read_bytes()
    if plistlib.loads(raw) != data:
        raise RuntimeError(f'Round-trip plist verification failed for {dest}')
    return hashlib.sha256(raw).hexdigest()


def stage_v57_overlay(os_root: Path, output_dir: Path, use_plutil: bool = True,
                      tele_sources: dict[str, Path] | None = None, calibration: Path | None = None) -> dict:
    src_v57 = os_root / 'System/Library/PrivateFrameworks/CMCapture.framework/V57'
    if not src_v57.is_dir():
        raise SystemExit(f'Missing V57 CMCapture directory in OS mount: {src_v57}')

    out_v57 = output_dir / 'V57'
    out_v57.mkdir(parents=True, exist_ok=True)
    files_report: dict[str, dict] = {}

    # 1. BringupDefaultOverrides.plist (authored fresh; read by CMCaptureGestalt)
    bdo = build_bringup_default_overrides(tele_sources is not None)
    bdo_path = out_v57 / 'BringupDefaultOverrides.plist'
    bdo_sha = write_binary_plist(bdo, bdo_path, use_plutil=use_plutil)
    files_report['BringupDefaultOverrides.plist'] = {
        'sha256': bdo_sha,
        'bytes': bdo_path.stat().st_size,
        'override_keys': len(bdo['AVFCaptureBringupDefaultOverrides']),
    }

    # 2. AVCaptureSession.plist
    avc_src = src_v57 / 'AVCaptureSession.plist'
    avc_in = set_dual_wide_magnification(plistlib.loads(avc_src.read_bytes()), calibration)
    if tele_sources is not None:
        avc_in = add_tele_session(avc_in, tele_sources, calibration)
    avc_data, avc_stats = transform_avcapture_session(avc_in)
    avc_dst = out_v57 / 'AVCaptureSession.plist'
    avc_sha = write_binary_plist(avc_data, avc_dst, use_plutil=use_plutil)
    files_report['AVCaptureSession.plist'] = {
        'source_sha256': hashlib.sha256(avc_src.read_bytes()).hexdigest(),
        'sha256': avc_sha,
        'bytes': avc_dst.stat().st_size,
        'stats': avc_stats,
    }

    # 3. Front*-DeviceInfoBase.plist
    for name in FRONT_DEVICE_INFO_FILES:
        src = src_v57 / name
        if not src.is_file():
            raise SystemExit(f'Missing expected V57 front camera plist: {src}')
        transformed, stats = transform_device_info_base(plistlib.loads(src.read_bytes()))
        dst = out_v57 / name
        sha = write_binary_plist(transformed, dst, use_plutil=use_plutil)
        files_report[name] = {
            'source_sha256': hashlib.sha256(src.read_bytes()).hexdigest(),
            'sha256': sha,
            'bytes': dst.stat().st_size,
            'stats': stats,
        }

    # 4. CameraSetup.plist
    cs_src = src_v57 / 'CameraSetup.plist'
    cs_in = plistlib.loads(cs_src.read_bytes())
    if tele_sources is not None:
        cs_in = add_tele_setup(cs_in, tele_sources)
    cs_data, cs_stats = transform_camera_setup(cs_in)
    cs_dst = out_v57 / 'CameraSetup.plist'
    cs_sha = write_binary_plist(cs_data, cs_dst, use_plutil=use_plutil)
    files_report['CameraSetup.plist'] = {
        'source_sha256': hashlib.sha256(cs_src.read_bytes()).hexdigest(),
        'sha256': cs_sha,
        'bytes': cs_dst.stat().st_size,
        'stats': cs_stats,
    }

    # 5. Copy all remaining untouched V57 files verbatim so XNU bindfs MNT_UNION
    #    readdir() exposes the full V57 directory (e.g. BackWide/BackSuperWide/Front
    #    IQTuning, ModuleConfig, SDOFRenderingParameters, Infrared/Metadata DeviceInfoBase).
    extra = [tele_sources['V53'] / name for name in TELE_FILES] if tele_sources is not None else []
    for src in [*sorted(src_v57.iterdir()), *extra]:
        if not src.is_file() or src.name in files_report:
            continue
        dst = out_v57 / src.name
        shutil.copy2(src, dst)
        dst.chmod(0o644)
        raw = dst.read_bytes()
        files_report[src.name] = {
            'sha256': hashlib.sha256(raw).hexdigest(),
            'bytes': len(raw),
            'passthrough': True,
        }

    revision = add_revision(out_v57, files_report, use_plutil)

    report = {
        'overlay_prefix': 'cmcapture-v57' if tele_sources is None else 'cmcapture-tele',
        'revision': revision,
        'mount_point': '/System/Library/PrivateFrameworks/CMCapture.framework/V57',
        'files': files_report,
    }
    (output_dir / 'report.json').write_text(json.dumps(report, indent=2) + '\n')
    return report


def run_self_test() -> None:
    with tempfile.TemporaryDirectory(prefix='cmcapture-v57-test-') as td:
        root = Path(td)
        v57 = root / 'os/System/Library/PrivateFrameworks/CMCapture.framework/V57'
        v57.mkdir(parents=True)

        avc_fixture = {
            'AVCaptureDeviceCommonSettings': {
                'LensSmudgeDetectionSupported': True,
                'SmartStyleRenderingVersion': 1,
                'SemanticRenderingVersion': 5,
                'realtimeFSDNetSupported': True,
                'smartCameraSupported': True,
                'SubjectRelightingPreviewVersion': 1,
                'SupportedSemanticSegmentationMatteURNs': ['urn:skin', 'urn:hair'],
                'RGBIRStereoFusionThresholdsEnabled': True,
                'DepthDataDeliveryConfigurations': {'DeepFusionSupported': True, 'CapturePipeliningSupported': True},
                'SWFRVersion': 2,
                'softISPSupported': True,
                'HEVCPreferred': True,
                'wideColorSupported': True,
                'faceTrackingSupported': True,
            },
            'AVCaptureDevices': [
                {
                    'uniqueName': 'Back Camera',
                    'stillImageNoiseReductionAndFusionScheme': 5,
                    'MultiStream': {
                        'AVCaptureDeviceFormats': {
                            'Photo': {
                                'SmartStyleRenderingSupported': True,
                                'SemanticRenderingSupported': True,
                                'DeepFusionSupported': True,
                                'LearnedNRSupported': True,
                                'LearnedHRNRSupported': True,
                                'LearnedFusionSupported': True,
                                'DeferredPhotoProcessingSupported': True,
                                'PortraitAutoSuggestSupported': True,
                                'CinematicVideoSupported': True,
                                'DigitalFlashRawNightModeSupported': True,
                                'FSDNetCompanionFormat': {'FESWidth': 1024},
                                'SupportedDepthDataFormats': ['320x240'],
                                'SWFRSupported': True,
                                'ConfigureForSoftISPSupport': True,
                                'VideoStabilizationSupported': True,
                                'Variants': {
                                    'Photo-10Bit': {
                                        'SmartStyleRenderingSupported': True,
                                        'HighPhotoQualitySupported': True,
                                    }
                                },
                            }
                        },
                        'DepthDataFormats': {
                            'Common': {'DepthSupported': True},
                        },
                    },
                },
                {
                    'uniqueName': 'Back Dual Wide Camera',
                    'synchronizedStreamsBaseZoomFactorOverrides': {'PortTypeBack': 1.9087,
                                                                   'PortTypeBackSuperWide': 1.0},
                },
            ],
        }
        cs_fixture = {
            'TuningParameters': {
                'Common': {
                    'PersonSemantics': {'Version': 7},
                    'LearnedMattingParameters': {'Version': 5},
                    'DeepFusion': {'Version': 2},
                    'DeepZoomParameters': {'Version': 2},
                    'MattingParameters': {'Version': 2},
                    'NRFParameters': {'Version': 4, 'DeviceGeneration': 300},
                }
            }
        }
        front_fixture = {
            'MultiStream': {
                'AVCaptureDeviceFormats': {
                    '12MP': {
                        'SmartStyleRenderingSupported': True,
                        'ZeroShutterLagWithDepthSupported': True,
                        'StagePreviewRenderingSupported': True,
                        'StudioAndContourPreviewRenderingSupported': True,
                        'SupportedDepthDataFormats': ['160x120'],
                        'ConfigureForSoftISPSupport': True,
                    }
                },
                'DepthDataFormats': {'Common': {'DepthSupported': True}},
            }
        }

        (v57 / 'AVCaptureSession.plist').write_bytes(plistlib.dumps(avc_fixture, fmt=plistlib.FMT_BINARY))
        (v57 / 'CameraSetup.plist').write_bytes(plistlib.dumps(cs_fixture, fmt=plistlib.FMT_BINARY))
        for name in FRONT_DEVICE_INFO_FILES:
            (v57 / name).write_bytes(plistlib.dumps(front_fixture, fmt=plistlib.FMT_BINARY))

        out = root / 'out'
        report = stage_v57_overlay(root / 'os', out)

        bdo = plistlib.loads((out / 'V57/BringupDefaultOverrides.plist').read_bytes())
        ov = bdo['AVFCaptureBringupDefaultOverrides']
        assert ov['CMGQHasAppleNeuralEngine'] == 0
        assert ov['AVGQGYSWMQKMTMQOUYQ2AKUCKEN6AA'] == 0
        assert ov['AVGQCACKZRYIKJ5BE2QI3FAY65ZYJA'] == 0
        assert ov['CMGQDeviceSupportsCameraDeferredProcessing'] == 0
        assert ov['CMGQPearlCameraCapability'] == 0
        assert len(ov) == len(BRINGUP_DEFAULT_OVERRIDES)

        avc = plistlib.loads((out / 'V57/AVCaptureSession.plist').read_bytes())
        c = avc['AVCaptureDeviceCommonSettings']
        assert c['LensSmudgeDetectionSupported'] is False
        assert c['SmartStyleRenderingVersion'] == 0
        assert c['SemanticRenderingVersion'] == 0
        assert c['realtimeFSDNetSupported'] is False
        assert c['smartCameraSupported'] is False
        assert c['SupportedSemanticSegmentationMatteURNs'] == []
        assert c['DepthDataDeliveryConfigurations']['DeepFusionSupported'] is False
        assert c['DepthDataDeliveryConfigurations']['CapturePipeliningSupported'] is True
        assert c['SWFRVersion'] == 0 and c['softISPSupported'] is False and c['HEVCPreferred'] is True
        photo = avc['AVCaptureDevices'][0]['MultiStream']['AVCaptureDeviceFormats']['Photo']
        assert photo['SmartStyleRenderingSupported'] is False
        assert photo['Variants']['Photo-10Bit']['SmartStyleRenderingSupported'] is False
        assert photo['Variants']['Photo-10Bit']['HighPhotoQualitySupported'] is True
        assert 'FSDNetCompanionFormat' not in photo
        assert photo['SupportedDepthDataFormats'] == []
        assert photo['SWFRSupported'] is False and photo['ConfigureForSoftISPSupport'] is False
        assert avc['AVCaptureDevices'][0]['MultiStream']['DepthDataFormats']['Common']['DepthSupported'] is False

        cs = plistlib.loads((out / 'V57/CameraSetup.plist').read_bytes())
        tc = cs['TuningParameters']['Common']
        for k in CAMERA_SETUP_ZERO_VERSION_BLOCKS:
            assert tc[k]['Version'] == 0
        assert tc['MattingParameters']['Version'] == 2
        assert tc['NRFParameters'] == {'Version': 4, 'DeviceGeneration': 300}

        for name in FRONT_DEVICE_INFO_FILES:
            fd = plistlib.loads((out / 'V57' / name).read_bytes())
            f12 = fd['MultiStream']['AVCaptureDeviceFormats']['12MP']
            assert f12['SmartStyleRenderingSupported'] is False
            assert f12['ZeroShutterLagWithDepthSupported'] is False
            assert f12['SupportedDepthDataFormats'] == []
            assert f12['ConfigureForSoftISPSupport'] is False
            assert fd['MultiStream']['DepthDataFormats']['Common']['DepthSupported'] is False

        assert len(report['files']) == 6
    print('PASS: stage-cmcapture-v57 self-test passed (6 plists verified)')


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--os-root', type=Path, help='Mounted read-only IPSW OS root')
    parser.add_argument('--output', type=Path, help='Output staging directory')
    parser.add_argument('--tele-output', type=Path, help='Output staging directory of the overlay with the telephoto')
    parser.add_argument('--tele-cache', type=Path, help='Directory for the official files of --tele-output')
    parser.add_argument('--camera-calibration', type=Path,
                        help='Directory with com.xiaomi.dcal.wu.bin and com.xiaomi.dcal.wt3.bin of the phone')
    parser.add_argument('--patch-session', type=Path, nargs=2, metavar=('IN', 'OUT'),
                        help='Write the AVCaptureSession.plist IN with the values of --camera-calibration to OUT')
    parser.add_argument('--no-plutil', action='store_true', help='Serialize via Python plistlib binary')
    parser.add_argument('--self-test', action='store_true', help='Run built-in unit self-test and exit')
    args = parser.parse_args()

    if args.self_test:
        run_self_test()
        return

    if args.patch_session:
        if not args.camera_calibration:
            parser.error('--patch-session needs --camera-calibration')
        names = patch_session(*args.patch_session, args.camera_calibration)
        print(f"PASS: {', '.join(names)} -> {args.patch_session[1]}")
        return

    if not args.os_root or not args.output:
        parser.error('--os-root and --output are required unless --self-test is set')

    report = stage_v57_overlay(args.os_root, args.output, use_plutil=not args.no_plutil,
                               calibration=args.camera_calibration)
    print(f"PASS: staged {len(report['files'])} V57 CMCapture capability plists -> {args.output / 'V57'}")
    if args.tele_output:
        sources = fetch_tele_sources(args.tele_cache or args.tele_output / 'sources')
        report = stage_v57_overlay(args.os_root, args.tele_output, use_plutil=not args.no_plutil, tele_sources=sources,
                                   calibration=args.camera_calibration)
        print(f"PASS: staged {len(report['files'])} telephoto CMCapture plists -> {args.tele_output / 'V57'}")


if __name__ == '__main__':
    main()
