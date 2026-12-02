# YamaNX macOS — DBI USB Doğrudan Türkçe Yama & Oyun Yükleyici

Nintendo Switch'inizi **DBI → Run MTP responder** üzerinden USB ile Mac'e bağlayarak doğrudan Switch SD kartına Türkçe yama, oyun (`.nsp`, `.nsz`, `.xci`, `.xcz`), güncelleme (Update) ve DLC kurulumu yapan yerel SwiftUI macOS uygulaması.

## Özellikler
- **DBI USB MTP Bağlantısı (`libmtp` uncached mod):** Büyük SD kartlarda beklemeden ~100 ms içinde bağlanır.
- **Otomatik USB Çakışma Çözümü:** Mac'te USB hattını kilitleyen `Android File Transfer Agent` / `OpenMTP` süreçlerini bağlanırken otomatik kapatır.
- **Oyun & Sürüm Kontrolü:** `4: Installed games` (`InstalledApplications.csv`) üzerinden konsolda kurulu oyunları, `Build` sürümlerini ve DLC sayılarını okur (`prod.keys` eksikse kullanıcıyı uyarır ve `7: Saves` yedeğiyle listeler).
- **Switch `YamaNX.nro` ile %100 Uyumlu:** Yamaları `atmosphere/contents/<TitleID>/` ve `atmosphere/exefs_patches/` düzenine çıkarıp `YamaNX_manifest.txt` üretir; eski `romfs_metadata.bin` önbelleğini temizler.
- **Oyun & DLC Kuyruğu:** Klasör veya sürükle-bırak ile `.nsp/.nsz/.xci/.xcz` paketlerini `1. Ana Oyun → 2. Güncelleme → 3. DLC` sırasıyla DBI `MicroSD install` / `NAND install` üzerinden kurar; eşleşen Türkçe yama varsa otomatik kurabilir.
- **Ham `.zip` İndirme:** Switch bağlı olmasa bile herhangi bir yamanın orijinal `.zip` arşivini Mac'e indirir.

## Derleme ve Paketleme (macOS 14+)
```bash
brew install libmtp
cd YamaNX_macOS
swift test
./build_app.sh
```
Derleme sonunda bağımsız çalışan `YamaNX_macOS/dist/YamaNX.app` paketi üretilir.
