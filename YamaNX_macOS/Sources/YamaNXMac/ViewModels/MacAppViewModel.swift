import Foundation
import SwiftUI
import AppKit
import UniformTypeIdentifiers

public enum BrowseTab: String, CaseIterable, Identifiable {
    case gameInstaller = "Oyun & DLC Yükle"
    case switchGames = "Switch'imdeki Oyunlar"
    case installedPatches = "Kurulu Yamalar"
    case allPatches = "Tüm Arşiv"
    case favorites = "Favoriler"
    
    public var id: String { rawValue }
    
    public var icon: String {
        switch self {
        case .gameInstaller: return "externaldrive.fill.badge.plus"
        case .switchGames: return "gamecontroller.fill"
        case .installedPatches: return "checkmark.seal.fill"
        case .allPatches: return "square.grid.2x2.fill"
        case .favorites: return "star.fill"
        }
    }
}

public enum CatalogSortOption: String, CaseIterable, Identifiable {
    case smart = "Akıllı Sıralama"
    case nameAsc = "İsim (A → Z)"
    case newest = "Son Eklenenler"
    case sizeAsc = "Boyut (Küçük → Büyük)"
    case sizeDesc = "Boyut (Büyük → Küçük)"
    
    public var id: String { rawValue }
}

public struct PendingInstallConfirmation: Identifiable {
    public var id: String { patch.titleId }
    public let patch: Patch
    public let title: String
    public let message: String
    public let confirmButtonTitle: String
}

@MainActor
public final class MacAppViewModel: ObservableObject {
    
    private static let remoteYamalarURL = URL(string: "https://gist.githubusercontent.com/sertay1/fd1ba783e1b1c57ddb0c11e2e6bf1ea7/raw/yamalar.txt")!
    private static let favoritesDefaultsKey = "YamaNXMac.Favorites"
    private static let autoCloseMTPDefaultsKey = "YamaNXMac.AutoCloseConflictingMTP"
    
    @Published public var allPatches: [Patch] = []
    @Published public var selectedTab: BrowseTab = .allPatches
    @Published public var searchQuery: String = ""
    @Published public var sortOption: CatalogSortOption = .smart
    
    @Published public var isLoadingCatalog: Bool = false
    @Published public var isScanningSwitch: Bool = false
    @Published public var inventory: SwitchInventorySnapshot? = nil
    @Published public var statusBannerMessage: String? = nil
    @Published public var isBannerError: Bool = false
    
    @Published public var autoCloseConflictingMTP: Bool {
        didSet {
            UserDefaults.standard.set(autoCloseConflictingMTP, forKey: Self.autoCloseMTPDefaultsKey)
        }
    }
    
    // Transfer / Install state
    @Published public var activePatchId: String? = nil
    @Published public var transferProgress: Double = 0.0
    @Published public var transferStatus: String = ""
    @Published public var pendingConfirmation: PendingInstallConfirmation? = nil
    
    // Game & DLC Installer Queue state
    @Published public var gameQueue: [SwitchGamePackageItem] = []
    @Published public var gameInstallDestination: GameInstallDestination = .sdCard
    @Published public var autoInstallMatchingTurkishPatches: Bool = true
    @Published public var isInstallingGameQueue: Bool = false
    @Published public var overallQueueProgress: Double = 0.0
    @Published public var overallQueueStatusText: String = ""
    
    private var favorites: Set<String> = []
    private let mtpService = DBIMTPService()
    private let sdService = SDVolumeService()
    private var activeBackend: SwitchBackend? = nil
    private var cancellationToken: TransferCancellationToken? = nil
    
    public init() {
        let savedAutoClose = UserDefaults.standard.object(forKey: Self.autoCloseMTPDefaultsKey) as? Bool
        self.autoCloseConflictingMTP = savedAutoClose ?? true
        
        if let savedFavs = UserDefaults.standard.stringArray(forKey: Self.favoritesDefaultsKey) {
            self.favorites = Set(savedFavs.map { $0.uppercased() })
        }
        
        loadCachedOrBundledCatalog()
        Task {
            await refreshCatalogFromRemote(silent: true)
            await connectAndScan(silentIfDisconnected: true)
        }
    }
    
    public var isConnected: Bool {
        inventory != nil && (activeBackend?.isConnected == true)
    }
    
    public var isBusyWithTransfer: Bool {
        activePatchId != nil || isInstallingGameQueue
    }
    
    public var selectedQueueCount: Int {
        gameQueue.filter(\.isSelected).count
    }
    
    public var selectedQueueTotalBytes: UInt64 {
        gameQueue.filter(\.isSelected).reduce(0) { $0 + $1.fileSize }
    }
    
    public var formattedSelectedQueueSize: String {
        ByteCountFormatter.string(fromByteCount: Int64(selectedQueueTotalBytes), countStyle: .file)
    }
    
    /// Matching Turkish patches in YamaNX catalog for the games currently in `gameQueue`.
    public var matchedPatchesForQueue: [Patch] {
        let selectedItems = gameQueue.filter(\.isSelected)
        guard !selectedItems.isEmpty else { return [] }
        
        var matchedTids = Set<String>()
        var fallbackNormNames = Set<String>()
        for item in selectedItems {
            if let baseTid = item.baseTitleId {
                matchedTids.insert(baseTid.uppercased())
            } else if item.kind == .baseGame {
                let norm = Self.normalizeForSearch(item.cleanTitle)
                if norm.count >= 4 {
                    fallbackNormNames.insert(norm)
                }
            }
        }
        
        return allPatches.filter { p in
            if matchedTids.contains(p.titleId) { return true }
            if !fallbackNormNames.isEmpty && fallbackNormNames.contains(p.normalizedName) { return true }
            return false
        }
    }
    
    public var switchGamesWithPatchesCount: Int {
        allPatches.filter(\.gameInstalledOnSwitch).count
    }
    
    public var installedPatchesCount: Int {
        allPatches.filter { $0.installState.isInstalled }.count
    }
    
    public var favoritesCount: Int {
        allPatches.filter(\.isFavorited).count
    }
    
    public var filteredPatches: [Patch] {
        let normQuery = Self.normalizeForSearch(searchQuery)
        
        var list = allPatches.filter { p in
            switch selectedTab {
            case .gameInstaller:
                return false
            case .switchGames:
                guard p.gameInstalledOnSwitch else { return false }
            case .installedPatches:
                guard p.installState.isInstalled else { return false }
            case .allPatches:
                break
            case .favorites:
                guard p.isFavorited else { return false }
            }
            
            if !normQuery.isEmpty {
                let tidMatch = p.titleId.lowercased().contains(searchQuery.trimmingCharacters(in: .whitespaces).lowercased())
                let translatorMatch = Self.normalizeForSearch(p.translator).contains(normQuery)
                if !p.normalizedName.contains(normQuery) && !tidMatch && !translatorMatch {
                    return false
                }
            }
            return true
        }
        
        switch sortOption {
        case .smart:
            list.sort { a, b in
                let rankA = Self.smartSortRank(a)
                let rankB = Self.smartSortRank(b)
                if rankA != rankB { return rankA < rankB }
                return a.name.localizedCaseInsensitiveCompare(b.name) == .orderedAscending
            }
        case .nameAsc:
            list.sort { $0.name.localizedCaseInsensitiveCompare($1.name) == .orderedAscending }
        case .newest:
            list.sort { $0.originalIndex > $1.originalIndex }
        case .sizeAsc:
            list.sort { $0.sizeBytes < $1.sizeBytes }
        case .sizeDesc:
            list.sort { $0.sizeBytes > $1.sizeBytes }
        }
        
        return list
    }
    
    private static func smartSortRank(_ p: Patch) -> Int {
        // Prioritize installed Switch games that need a patch & match version first!
        if p.gameInstalledOnSwitch && !p.installState.isInstalled {
            switch p.compatibility {
            case .compatible: return 0
            case .patchVersionUnspecified, .switchVersionUnknown: return 1
            case .mismatch: return 2
            default: return 3
            }
        }
        if p.gameInstalledOnSwitch && p.installState.isInstalled {
            return 4
        }
        if p.installState.isInstalled {
            return 5
        }
        return 6
    }
    
    // MARK: - Catalog Loading & Parsing
    
    private var appSupportDir: URL {
        let base = FileManager.default.urls(for: .applicationSupportDirectory, in: .userDomainMask).first
            ?? FileManager.default.temporaryDirectory
        let dir = base.appendingPathComponent("YamaNX", isDirectory: true)
        try? FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        return dir
    }
    
    private func loadCachedOrBundledCatalog() {
        let cachedURL = appSupportDir.appendingPathComponent("yamalar.txt")
        if let text = try? String(contentsOf: cachedURL, encoding: .utf8), text.count > 500 {
            let parsed = Self.parseYamalar(text, favorites: favorites)
            if !parsed.isEmpty {
                self.allPatches = parsed
                return
            }
        }
        
        // Try bundled yamalar.txt inside .app/Contents/Resources or repo ../YamaNX_PC/yamalar.txt
        var candidateURLs: [URL] = []
        if let resURL = Bundle.main.url(forResource: "yamalar", withExtension: "txt") {
            candidateURLs.append(resURL)
        }
        let cwdURL = URL(fileURLWithPath: FileManager.default.currentDirectoryPath)
        candidateURLs.append(cwdURL.appendingPathComponent("YamaNX_PC/yamalar.txt"))
        candidateURLs.append(cwdURL.deletingLastPathComponent().appendingPathComponent("YamaNX_PC/yamalar.txt"))
        
        for url in candidateURLs {
            if let text = try? String(contentsOf: url, encoding: .utf8), text.count > 500 {
                let parsed = Self.parseYamalar(text, favorites: favorites)
                if !parsed.isEmpty {
                    self.allPatches = parsed
                    return
                }
            }
        }
    }
    
    public func refreshCatalogFromRemote(silent: Bool = false) async {
        if !silent { isLoadingCatalog = true }
        defer { if !silent { isLoadingCatalog = false } }
        
        do {
            var req = URLRequest(url: Self.remoteYamalarURL)
            req.timeoutInterval = 20
            let (data, resp) = try await URLSession.shared.data(for: req)
            guard let http = resp as? HTTPURLResponse, http.statusCode == 200,
                  let text = String(data: data, encoding: .utf8), text.count > 500 else {
                if !silent {
                    showBanner("Yama listesi sunucudan güncellenemedi.", isError: true)
                }
                return
            }
            let parsed = Self.parseYamalar(text, favorites: favorites)
            guard !parsed.isEmpty else { return }
            
            try? text.write(to: appSupportDir.appendingPathComponent("yamalar.txt"), atomically: true, encoding: .utf8)
            self.allPatches = parsed
            applyInventoryToPatches()
            if !silent {
                showBanner("Yama arşivi güncellendi (\(parsed.count) yama).", isError: false)
            }
        } catch {
            if !silent {
                showBanner("Yama arşivi güncellenemedi: \(error.localizedDescription)", isError: true)
            }
        }
    }
    
    public static func parseYamalar(_ rawText: String, favorites: Set<String>) -> [Patch] {
        var list: [Patch] = []
        let lines = rawText.components(separatedBy: .newlines)
        var indexCounter = 0
        
        for rawLine in lines {
            let line = rawLine.trimmingCharacters(in: .whitespacesAndNewlines)
            if line.isEmpty || line.hasPrefix("#") { continue }
            
            let parts = line.split(separator: "|", omittingEmptySubsequences: false).map {
                String($0).trimmingCharacters(in: .whitespacesAndNewlines)
            }
            guard parts.count >= 3 else { continue }
            
            let name = parts[0]
            let tid = parts[1].filter { $0.isLetter || $0.isNumber }.uppercased()
            let url = parts[2]
            guard !name.isEmpty, tid.count == 16, !url.isEmpty else { continue }
            
            var translator = ""
            var version = ""
            var sizeStr = ""
            
            if parts.count >= 6 {
                translator = parts[3]
                version = parts[4]
                sizeStr = parts[5]
            } else if parts.count == 5 {
                translator = parts[3]
                if isSizeField(parts[4]) {
                    sizeStr = parts[4]
                } else {
                    version = parts[4]
                }
            } else if parts.count == 4 {
                if isSizeField(parts[3]) {
                    sizeStr = parts[3]
                } else {
                    translator = parts[3]
                }
            }
            
            let patch = Patch(
                name: name,
                normalizedName: normalizeForSearch(name),
                titleId: tid,
                url: url,
                translator: translator.isEmpty ? "Belirtilmemiş" : translator,
                patchVersion: version,
                size: sizeStr.isEmpty ? "—" : sizeStr,
                originalIndex: indexCounter,
                sizeBytes: parseSizeBytes(sizeStr),
                isFavorited: favorites.contains(tid)
            )
            list.append(patch)
            indexCounter += 1
        }
        return list
    }
    
    private static func isSizeField(_ s: String) -> Bool {
        let u = s.uppercased()
        return u.hasSuffix("MB") || u.hasSuffix("GB") || u.hasSuffix("KB") || u.hasSuffix(" B")
    }
    
    private static func parseSizeBytes(_ s: String) -> Int64 {
        let u = s.uppercased().trimmingCharacters(in: .whitespaces)
        let numPart = u
            .replacingOccurrences(of: "GB", with: "")
            .replacingOccurrences(of: "MB", with: "")
            .replacingOccurrences(of: "KB", with: "")
            .replacingOccurrences(of: "B", with: "")
            .replacingOccurrences(of: ",", with: ".")
            .trimmingCharacters(in: .whitespaces)
        guard let val = Double(numPart) else { return 0 }
        if u.contains("GB") { return Int64(val * 1024 * 1024 * 1024) }
        if u.contains("MB") { return Int64(val * 1024 * 1024) }
        if u.contains("KB") { return Int64(val * 1024) }
        return Int64(val)
    }
    
    public static func normalizeForSearch(_ text: String) -> String {
        let map: [Character: String] = [
            "ç": "c", "Ç": "c",
            "ğ": "g", "Ğ": "g",
            "ı": "i", "I": "i", "İ": "i",
            "ö": "o", "Ö": "o",
            "ş": "s", "Ş": "s",
            "ü": "u", "Ü": "u"
        ]
        var out = ""
        out.reserveCapacity(text.count)
        for ch in text {
            if let mapped = map[ch] {
                out.append(mapped)
            } else {
                for scalar in String(ch).folding(options: [.diacriticInsensitive, .caseInsensitive], locale: Locale(identifier: "en_US_POSIX")) {
                    if scalar.isLetter || scalar.isNumber {
                        out.append(scalar.lowercased())
                    }
                }
            }
        }
        return out
    }
    
    // MARK: - Favorites
    
    public func toggleFavorite(_ patch: Patch) {
        let tid = patch.titleId.uppercased()
        if favorites.contains(tid) {
            favorites.remove(tid)
        } else {
            favorites.insert(tid)
        }
        UserDefaults.standard.set(Array(favorites), forKey: Self.favoritesDefaultsKey)
        if let idx = allPatches.firstIndex(where: { $0.titleId == tid }) {
            allPatches[idx].isFavorited = favorites.contains(tid)
        }
    }
    
    // MARK: - Switch Connection & Inventory Scan
    
    public func connectAndScan(silentIfDisconnected: Bool = false) async {
        guard !isScanningSwitch && !isBusyWithTransfer else { return }
        isScanningSwitch = true
        defer { isScanningSwitch = false }
        
        let knownIds = Set(allPatches.map(\.titleId))
        
        // 1. Try DBI USB MTP first
        do {
            try await mtpService.connect(autoCloseConflicts: autoCloseConflictingMTP)
            let snap = try await mtpService.scanInventory(knownPatchTitleIds: knownIds)
            self.activeBackend = mtpService
            self.inventory = snap
            applyInventoryToPatches()
            
            let matchCount = switchGamesWithPatchesCount
            if selectedTab != .gameInstaller && matchCount > 0 {
                selectedTab = .switchGames
            }
            if let warn = snap.warnings.first {
                showBanner(warn, isError: false)
            } else {
                showBanner("Switch bağlandı! Konsolda \(snap.installedGames.count) oyun tarandı, \(matchCount) Türkçe yama eşleşti.", isError: false)
            }
            return
        } catch {
            mtpService.disconnect()
            // 2. Fallback: Check if Switch SD card is mounted via Hekate UMS / card reader
            if let sdURL = SDVolumeService.detectMountedSwitchSD() {
                sdService.setVolume(sdURL)
                if let snap = try? await sdService.scanInventory(knownPatchTitleIds: knownIds) {
                    self.activeBackend = sdService
                    self.inventory = snap
                    applyInventoryToPatches()
                    showBanner("SD Kart bağlandı (\(sdURL.lastPathComponent)).", isError: false)
                    return
                }
            }
            
            self.activeBackend = nil
            self.inventory = nil
            applyInventoryToPatches()
            if !silentIfDisconnected {
                showBanner(error.localizedDescription, isError: true)
            }
        }
    }
    
    public func disconnectSwitch() {
        guard !isBusyWithTransfer else { return }
        activeBackend?.disconnect()
        activeBackend = nil
        inventory = nil
        applyInventoryToPatches()
        if selectedTab == .switchGames {
            selectedTab = .allPatches
        }
        showBanner("Switch bağlantısı güvenli şekilde kapatıldı.", isError: false)
    }
    
    public func chooseManualSDFolder() {
        let panel = NSOpenPanel()
        panel.title = "Switch SD Kart Kök Klasörünü Seçin"
        panel.message = "İçinde 'atmosphere' klasörü bulunan SD kart sürücüsünü seçin."
        panel.canChooseDirectories = true
        panel.canChooseFiles = false
        panel.allowsMultipleSelection = false
        
        guard panel.runModal() == .OK, let pickedURL = panel.url else { return }
        let rootURL: URL
        if pickedURL.lastPathComponent.lowercased() == "atmosphere" {
            rootURL = pickedURL.deletingLastPathComponent()
        } else {
            rootURL = pickedURL
        }
        
        let atmoURL = rootURL.appendingPathComponent("atmosphere")
        try? FileManager.default.createDirectory(at: atmoURL.appendingPathComponent("contents"), withIntermediateDirectories: true)
        
        sdService.setVolume(rootURL)
        Task {
            isScanningSwitch = true
            defer { isScanningSwitch = false }
            let knownIds = Set(allPatches.map(\.titleId))
            if let snap = try? await sdService.scanInventory(knownPatchTitleIds: knownIds) {
                self.activeBackend = sdService
                self.inventory = snap
                applyInventoryToPatches()
                showBanner("SD Kart dizini bağlandı: \(rootURL.path)", isError: false)
            }
        }
    }
    
    private func applyInventoryToPatches() {
        let snap = inventory
        let isConn = snap != nil
        let hasFullGameInv: Bool = {
            guard let snap else { return false }
            if case .dbiMTP = snap.mode {
                return !snap.installedGames.isEmpty || snap.warnings.isEmpty
            }
            return false
        }()
        let fallbackNormalizedNames: Set<String> = Set(
            (snap?.installedGameNamesFallback ?? [])
                .map { Self.normalizeForSearch($0) }
                .filter { $0.count >= 3 }
        )
        
        for i in allPatches.indices {
            let tid = allPatches[i].titleId
            let exactGame = snap?.installedGames[tid]
            let fallbackMatched = (exactGame == nil) && fallbackNormalizedNames.contains(allPatches[i].normalizedName)
            let patchState = snap?.installedPatches[tid] ?? .notInstalled
            
            allPatches[i].installState = patchState
            allPatches[i].gameInstalledOnSwitch = (exactGame != nil) || fallbackMatched
            allPatches[i].switchGameVersion = exactGame?.activeDisplayVersion
            allPatches[i].switchRawVersion = exactGame?.rawVersionNumber
            allPatches[i].switchDlcCount = exactGame?.dlcCount ?? 0
            
            if let exactGame {
                allPatches[i].compatibility = VersionMatcher.evaluate(
                    patchVersionRaw: allPatches[i].patchVersion,
                    installedGame: exactGame,
                    isDeviceConnected: isConn,
                    hasInstalledGamesInventory: hasFullGameInv
                )
            } else if fallbackMatched {
                let core = VersionMatcher.extractCoreVersion(from: allPatches[i].patchVersion) ?? ""
                allPatches[i].compatibility = .switchVersionUnknown(patchCoreVersion: core)
            } else {
                allPatches[i].compatibility = VersionMatcher.evaluate(
                    patchVersionRaw: allPatches[i].patchVersion,
                    installedGame: nil,
                    isDeviceConnected: isConn,
                    hasInstalledGamesInventory: hasFullGameInv
                )
            }
        }
    }
    
    // MARK: - One-Click Verification, Installation & Uninstallation
    
    public func requestInstall(_ patch: Patch) {
        guard !isBusyWithTransfer else { return }
        
        Task {
            // If not yet connected, connect & scan automatically right now!
            if !isConnected {
                await connectAndScan(silentIfDisconnected: false)
                guard isConnected else { return }
            }
            
            guard let refreshedPatch = allPatches.first(where: { $0.titleId == patch.titleId }) else { return }
            
            switch refreshedPatch.compatibility {
            case .compatible, .patchVersionUnspecified:
                await executeInstall(refreshedPatch)
                
            case .switchVersionUnknown(let patchCoreVer):
                if patchCoreVer.isEmpty {
                    await executeInstall(refreshedPatch)
                } else {
                    pendingConfirmation = PendingInstallConfirmation(
                        patch: refreshedPatch,
                        title: "Sürüm Otomatik Doğrulanamadı",
                        message: """
                        DBI üzerinden konsoldaki oyun sürümü okunamadığı için (sdmc:/switch/prod.keys eksik olabilir) bu yamanın sürümü otomatik doğrulanamadı.
                        
                        • Yamanın Gerektirdiği Sürüm: v\(patchCoreVer) (\(refreshedPatch.patchVersion))
                        
                        Switch ana menüsünde "\(refreshedPatch.name)" üzerine gelip (+) tuşuna basarak oyununuzun v\(patchCoreVer) sürümünde olduğunu kontrol ettiniz mi? Farklı sürümlerde yama çalışmaz veya oyun hata verebilir.
                        """,
                        confirmButtonTitle: "Sürümüm Uygun, Kuruluma Devam Et"
                    )
                }
                
            case .mismatch(let switchVer, let patchVer):
                pendingConfirmation = PendingInstallConfirmation(
                    patch: refreshedPatch,
                    title: "Sürüm Uyuşmazlığı Tespit Edildi",
                    message: """
                    Switch'inizdeki "\(refreshedPatch.name)" sürümü ile Türkçe yamanın hazırlandığı sürüm birbiriyle eşleşmiyor:
                    
                    • Switch'teki Oyun Sürümü: v\(switchVer)
                    • Yamanın Hedef Sürümü: v\(patchVer) (\(refreshedPatch.patchVersion))
                    
                    Farklı sürüme kurulan yamalarda oyun açılışta hata verebilir (crash) veya metinler eksik görünebilir. Önce oyunun uygun güncellemesini yüklemeniz önerilir.
                    """,
                    confirmButtonTitle: "Riski Kabul Et ve Yine de Kur"
                )
                
            case .gameNotInstalled:
                pendingConfirmation = PendingInstallConfirmation(
                    patch: refreshedPatch,
                    title: "Oyun Switch'inizde Yüklü Görünmüyor",
                    message: """
                    "\(refreshedPatch.name)" (\(refreshedPatch.titleId)) konsolunuzun yüklü oyunlar listesinde bulunamadı.
                    
                    Yine de yama dosyalarını SD karttaki atmosphere/contents/\(refreshedPatch.titleId) klasörüne kurmak istiyor musunuz?
                    """,
                    confirmButtonTitle: "Yine de SD Karta Kur"
                )
                
            case .deviceDisconnected:
                showBanner("Switch bağlantısı kurulamadı. DBI > Run MTP responder ekranını açıp tekrar deneyin.", isError: true)
            }
        }
    }
    
    public func confirmPendingInstall() {
        guard let pending = pendingConfirmation else { return }
        pendingConfirmation = nil
        Task {
            await executeInstall(pending.patch)
        }
    }
    
    public func cancelActiveTransfer() {
        cancellationToken?.cancel()
        transferStatus = "İptal ediliyor..."
    }
    
    /// Downloads the raw Turkish patch `.zip` directly to the user's Mac (no Switch connection required).
    public func downloadRawPatchZip(_ patch: Patch) {
        guard !isBusyWithTransfer else { return }
        guard let remoteURL = URL(string: patch.url) else {
            showBanner("Geçersiz indirme bağlantısı.", isError: true)
            return
        }
        
        let panel = NSSavePanel()
        panel.title = "Ham Türkçe Yama Dosyasını Kaydet (.zip)"
        panel.canCreateDirectories = true
        panel.directoryURL = FileManager.default.urls(for: .downloadsDirectory, in: .userDomainMask).first
        
        let rawName = remoteURL.lastPathComponent.removingPercentEncoding ?? ""
        let suggestedName: String
        if !rawName.isEmpty && rawName.lowercased().hasSuffix(".zip") {
            suggestedName = rawName
        } else {
            let safeTitle = patch.name.replacingOccurrences(of: "/", with: "-").replacingOccurrences(of: ":", with: "-")
            suggestedName = "\(safeTitle) [\(patch.titleId)].zip"
        }
        panel.nameFieldStringValue = suggestedName
        
        guard panel.runModal() == .OK, let destURL = panel.url else { return }
        
        let token = TransferCancellationToken()
        self.cancellationToken = token
        self.activePatchId = patch.titleId
        self.transferProgress = 0.01
        self.transferStatus = "Ham ZIP indiriliyor (\(patch.size))..."
        
        Task { [weak self] in
            guard let self else { return }
            defer {
                self.activePatchId = nil
                self.cancellationToken = nil
                self.transferProgress = 0.0
                self.transferStatus = ""
            }
            
            do {
                if let localZip = PatchStager.bundledLocalPatchZipURL(for: patch.titleId) {
                    let fm = FileManager.default
                    if fm.fileExists(atPath: destURL.path) {
                        try fm.removeItem(at: destURL)
                    }
                    try fm.copyItem(at: localZip, to: destURL)
                    self.transferProgress = 1.0
                } else {
                    try await PatchStager.downloadArchive(
                        from: remoteURL,
                        to: destURL,
                        cancellation: token
                    ) { [weak self] frac in
                        Task { @MainActor [weak self] in
                            guard let self, self.activePatchId == patch.titleId else { return }
                            self.transferProgress = frac
                            self.transferStatus = "Ham ZIP indiriliyor... %\(Int(frac * 100))"
                        }
                    }
                }
                NSWorkspace.shared.activateFileViewerSelecting([destURL])
                self.showBanner("✓ Ham yama indirildi: \(destURL.lastPathComponent)", isError: false)
            } catch {
                if token.isCancelled {
                    self.showBanner("İndirme iptal edildi.", isError: false)
                } else {
                    self.showBanner("İndirme hatası: \(error.localizedDescription)", isError: true)
                }
            }
        }
    }
    
    private func executeInstall(_ patch: Patch) async {
        guard let backend = activeBackend, !isBusyWithTransfer else { return }
        
        let token = TransferCancellationToken()
        self.cancellationToken = token
        self.activePatchId = patch.titleId
        self.transferProgress = 0.01
        self.transferStatus = "Hazırlanıyor..."
        
        var stagedBundle: StagedPatchBundle? = nil
        defer {
            if let dir = stagedBundle?.stagingRootURL {
                try? FileManager.default.removeItem(at: dir)
            }
            self.activePatchId = nil
            self.cancellationToken = nil
            self.transferProgress = 0.0
            self.transferStatus = ""
        }
        
        do {
            // Phase 1 (0% -> 55%): Download ZIP on Mac & prepare Atmosphere layout + manifest
            let bundle = try await PatchStager.downloadAndStage(
                patch: patch,
                cancellation: token
            ) { [weak self] stageFrac, msg in
                Task { @MainActor [weak self] in
                    guard let self, self.activePatchId == patch.titleId else { return }
                    self.transferProgress = stageFrac * 0.55
                    self.transferStatus = msg
                }
            }
            stagedBundle = bundle
            
            // Phase 2 (55% -> 100%): Push directly into Switch via DBI MTP (or SD volume)
            try await backend.installStagedBundle(
                bundle,
                cancellation: token
            ) { [weak self] mtpFrac, msg in
                Task { @MainActor [weak self] in
                    guard let self, self.activePatchId == patch.titleId else { return }
                    self.transferProgress = 0.55 + (mtpFrac * 0.45)
                    self.transferStatus = msg
                }
            }
            
            // Update local model state immediately
            if let idx = allPatches.firstIndex(where: { $0.titleId == patch.titleId }) {
                allPatches[idx].installState = .installedWithManifest
            }
            if let oldInv = inventory {
                var newPatches = oldInv.installedPatches
                newPatches[patch.titleId] = .installedWithManifest
                inventory = SwitchInventorySnapshot(
                    mode: oldInv.mode,
                    sdFreeBytes: oldInv.sdFreeBytes,
                    sdTotalBytes: oldInv.sdTotalBytes,
                    nandFreeBytes: oldInv.nandFreeBytes,
                    supportsSDGameInstall: oldInv.supportsSDGameInstall,
                    supportsNANDGameInstall: oldInv.supportsNANDGameInstall,
                    installedGames: oldInv.installedGames,
                    installedGameNamesFallback: oldInv.installedGameNamesFallback,
                    installedPatches: newPatches,
                    warnings: oldInv.warnings
                )
            }
            showBanner("✓ \"\(patch.name)\" Türkçe yaması Switch'inize başarıyla kuruldu!", isError: false)
        } catch {
            if token.isCancelled {
                showBanner("Kurulum iptal edildi.", isError: false)
            } else {
                showBanner("Kurulum hatası: \(error.localizedDescription)", isError: true)
            }
        }
    }
    
    public func uninstall(_ patch: Patch) {
        guard let backend = activeBackend, !isBusyWithTransfer else { return }
        
        Task { [weak self] in
            guard let self else { return }
            self.activePatchId = patch.titleId
            self.transferProgress = 0.3
            self.transferStatus = "Switch'ten kaldırılıyor..."
            defer {
                self.activePatchId = nil
                self.transferProgress = 0.0
                self.transferStatus = ""
            }
            
            do {
                try await backend.uninstallPatch(titleId: patch.titleId) { [weak self] msg in
                    Task { @MainActor [weak self] in
                        self?.transferStatus = msg
                    }
                }
                if let idx = allPatches.firstIndex(where: { $0.titleId == patch.titleId }) {
                    allPatches[idx].installState = .notInstalled
                }
                if let oldInv = inventory {
                    var newPatches = oldInv.installedPatches
                    newPatches.removeValue(forKey: patch.titleId)
                    inventory = SwitchInventorySnapshot(
                        mode: oldInv.mode,
                        sdFreeBytes: oldInv.sdFreeBytes,
                        sdTotalBytes: oldInv.sdTotalBytes,
                        nandFreeBytes: oldInv.nandFreeBytes,
                        supportsSDGameInstall: oldInv.supportsSDGameInstall,
                        supportsNANDGameInstall: oldInv.supportsNANDGameInstall,
                        installedGames: oldInv.installedGames,
                        installedGameNamesFallback: oldInv.installedGameNamesFallback,
                        installedPatches: newPatches,
                        warnings: oldInv.warnings
                    )
                }
                showBanner("\"\(patch.name)\" yaması Switch'ten kaldırıldı.", isError: false)
            } catch {
                showBanner("Kaldırma hatası: \(error.localizedDescription)", isError: true)
            }
        }
    }
    
    // MARK: - Game & DLC Package Queue Installation (NSP / NSZ / XCI / XCZ)
    
    public func pickGameFolderOrFiles() {
        guard !isBusyWithTransfer else { return }
        let panel = NSOpenPanel()
        panel.title = "Switch Oyun Klasörünü veya Paketlerini Seçin"
        panel.message = "İçinde .nsp, .nsz, .xci veya .xcz bulunan bir oyun klasörünü ya da birden fazla dosyayı seçebilirsiniz."
        panel.canChooseDirectories = true
        panel.canChooseFiles = true
        panel.allowsMultipleSelection = true
        
        if panel.runModal() == .OK, !panel.urls.isEmpty {
            addGamePackageURLs(panel.urls, replaceExisting: gameQueue.isEmpty)
        }
    }
    
    public func addGamePackageURLs(_ urls: [URL], replaceExisting: Bool = false) {
        guard !isBusyWithTransfer else { return }
        let scanned = SwitchPackageParser.scanURLs(urls)
        guard !scanned.isEmpty else {
            showBanner("Seçilen konumda kurulabilir Switch paketi (.nsp, .nsz, .xci, .xcz) bulunamadı.", isError: true)
            return
        }
        
        if replaceExisting {
            gameQueue = scanned
        } else {
            let existingPaths = Set(gameQueue.map { $0.fileURL.standardizedFileURL.path })
            let combinedURLs = gameQueue.map(\.fileURL) + scanned.filter { !existingPaths.contains($0.fileURL.standardizedFileURL.path) }.map(\.fileURL)
            gameQueue = SwitchPackageParser.scanURLs(combinedURLs)
        }
        selectedTab = .gameInstaller
    }
    
    public func toggleQueueItem(_ id: UUID) {
        guard !isInstallingGameQueue, let idx = gameQueue.firstIndex(where: { $0.id == id }) else { return }
        gameQueue[idx].isSelected.toggle()
    }
    
    public func removeQueueItem(_ id: UUID) {
        guard !isInstallingGameQueue else { return }
        gameQueue.removeAll { $0.id == id }
    }
    
    public func clearGameQueue() {
        guard !isInstallingGameQueue else { return }
        gameQueue.removeAll()
    }
    
    public func startGameQueueInstallation() {
        guard !isBusyWithTransfer else { return }
        let selectedIndices = gameQueue.indices.filter { gameQueue[$0].isSelected }
        guard !selectedIndices.isEmpty else {
            showBanner("Kurulum için en az bir oyun veya ek paket seçin.", isError: true)
            return
        }
        
        Task { [weak self] in
            guard let self else { return }
            if !self.isConnected {
                await self.connectAndScan(silentIfDisconnected: false)
                guard self.isConnected else { return }
            }
            
            guard let backend = activeBackend else { return }
            
            let token = TransferCancellationToken()
            self.cancellationToken = token
            self.isInstallingGameQueue = true
            self.overallQueueProgress = 0.0
            self.overallQueueStatusText = "DBI kurulum kuyruğu başlatılıyor..."
            
            // Reset selected item statuses
            for idx in selectedIndices {
                gameQueue[idx].status = .pending
            }
            
            let totalQueueBytes = max(selectedIndices.reduce(UInt64(0)) { $0 + self.gameQueue[$1].fileSize }, 1)
            var completedQueueBytes: UInt64 = 0
            let patchesToAutoInstall = autoInstallMatchingTurkishPatches ? matchedPatchesForQueue : []
            var allPackagesSucceeded = true
            
            for (stepPos, qIdx) in selectedIndices.enumerated() {
                if token.isCancelled {
                    allPackagesSucceeded = false
                    break
                }
                
                let item = gameQueue[qIdx]
                let stepLabel = "(\(stepPos + 1)/\(selectedIndices.count)) \(item.kind.badgeLabel): \(item.cleanTitle)"
                gameQueue[qIdx].status = .installing(progress: 0.0, speedBytesPerSec: 0)
                self.overallQueueStatusText = "\(stepLabel) hazırlanıyor..."
                
                let baseCompleted = completedQueueBytes
                do {
                    try await backend.installGamePackage(
                        localURL: item.fileURL,
                        remoteFileName: item.remoteSafeFileName,
                        fileSize: item.fileSize,
                        destination: gameInstallDestination,
                        cancellation: token
                    ) { [weak self] sent, total, speed in
                        Task { @MainActor [weak self] in
                            guard let self, self.isInstallingGameQueue else { return }
                            let itemFrac = min(Double(sent) / Double(max(total, 1)), 1.0)
                            if qIdx < self.gameQueue.count {
                                self.gameQueue[qIdx].status = .installing(progress: itemFrac, speedBytesPerSec: speed)
                            }
                            self.overallQueueProgress = min(Double(baseCompleted + sent) / Double(totalQueueBytes), 0.99)
                            let mbps = String(format: "%.1f MB/sn", speed / (1024.0 * 1024.0))
                            self.overallQueueStatusText = "Switch'e kuruluyor \(stepLabel) • %\(Int(itemFrac * 100)) (\(mbps))"
                        }
                    }
                    
                    gameQueue[qIdx].status = .completed
                    completedQueueBytes += item.fileSize
                    self.overallQueueProgress = min(Double(completedQueueBytes) / Double(totalQueueBytes), 1.0)
                } catch {
                    allPackagesSucceeded = false
                    if token.isCancelled {
                        gameQueue[qIdx].status = .skipped(reason: "İptal edildi")
                    } else {
                        gameQueue[qIdx].status = .failed(error: error.localizedDescription)
                        showBanner("Paket kurulum hatası (\(item.fileName)): \(error.localizedDescription)", isError: true)
                    }
                    break
                }
            }
            
            self.isInstallingGameQueue = false
            self.cancellationToken = nil
            self.overallQueueProgress = 0.0
            self.overallQueueStatusText = ""
            
            if token.isCancelled {
                showBanner("Oyun kurulum kuyruğu iptal edildi.", isError: false)
                return
            }
            
            // Refresh DBI inventory so newly installed game & its active Display Version appear immediately!
            let knownIds = Set(allPatches.map(\.titleId))
            if let snap = try? await backend.scanInventory(knownPatchTitleIds: knownIds) {
                self.inventory = snap
                applyInventoryToPatches()
            }
            
            guard allPackagesSucceeded else { return }
            
            // Optionally auto-install matching Turkish patch(es) right after the game + updates + DLCs!
            if !patchesToAutoInstall.isEmpty {
                for target in patchesToAutoInstall {
                    guard let refreshed = allPatches.first(where: { $0.titleId == target.titleId }) else { continue }
                    if refreshed.compatibility.isCompatibleWithoutWarning {
                        await executeInstall(refreshed)
                    } else if case .mismatch(let swVer, let pVer) = refreshed.compatibility {
                        pendingConfirmation = PendingInstallConfirmation(
                            patch: refreshed,
                            title: "Oyun Kuruldu — Türkçe Yama Sürüm Uyarısı",
                            message: """
                            Oyun ve ek paketler Switch'inize başarıyla kuruldu; ancak kurulan oyun sürümü (v\(swVer)) ile Türkçe yamanın hedef sürümü (v\(pVer)) farklı görünüyor.
                            
                            Yine de "\(refreshed.name)" Türkçe yamasını şimdi kurmak istiyor musunuz?
                            """,
                            confirmButtonTitle: "Türkçe Yamayı Yine de Kur"
                        )
                        return
                    }
                }
                showBanner("✓ Oyun, ek paketler ve Türkçe yama Switch'inize eksiksiz kuruldu!", isError: false)
            } else {
                showBanner("✓ Seçilen tüm oyun ve ek paketler (\(selectedIndices.count) adet) Switch'inize başarıyla kuruldu!", isError: false)
            }
        }
    }
    
    public func showBanner(_ message: String, isError: Bool) {
        self.statusBannerMessage = message
        self.isBannerError = isError
    }
}
