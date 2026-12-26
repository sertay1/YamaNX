# -*- mode: python ; coding: utf-8 -*-
# Mac paketi: pyinstaller --noconfirm YamaNX.Mac.spec  ->  dist/YamaNX.app
import re
VERSION = re.search(r'CURRENT_VERSION\s*=\s*"([^"]+)"', open('yamanx_pc.py', encoding='utf-8').read())[1]

a = Analysis(
    ['yamanx_pc.py'],
    datas=[('web', 'web'), ('yamalar.txt', '.')],
    hiddenimports=['bottle', 'bottle_websocket', 'gevent', 'geventwebsocket', 'webview', 'webview.platforms.cocoa',
                   'certifi', 'switch_cable_mac', 'ImageCaptureCore', 'PyObjCTools.AppHelper'],
    excludes=['pygame', 'tkinter'],
)
pyz = PYZ(a.pure)
exe = EXE(pyz, a.scripts, [], exclude_binaries=True, name='YamaNX', console=False, upx=False)
coll = COLLECT(exe, a.binaries, a.datas, name='YamaNX', upx=False)
app = BUNDLE(
    coll,
    name='YamaNX.app',
    icon='icon.jpg',
    bundle_identifier='com.sertay.yamanx.mac',
    version=VERSION,
    info_plist={
        'CFBundleDisplayName': 'YamaNX',
        'CFBundleDevelopmentRegion': 'tr',
        'LSMinimumSystemVersion': '11.0',
        'LSApplicationCategoryType': 'public.app-category.utilities',
        'NSHighResolutionCapable': True,
        'NSRequiresAquaSystemAppearance': False,
        # Arayüz uygulamanın kendi içinden (localhost) açılır
        'NSAppTransportSecurity': {'NSAllowsLocalNetworking': True},
        'NSCameraUsageDescription': "Kabloyla bağlı Switch'e yama gönderebilmek için gerekir. Fotoğraf veya video çekilmez.",
    },
)
