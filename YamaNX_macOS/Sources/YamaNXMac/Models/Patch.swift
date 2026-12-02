import Foundation

public enum PatchInstallState: Equatable, Hashable {
    case notInstalled
    case installedWithManifest   // YamaNX_manifest.txt exists
    case installedManual         // romfs or exefs exists without manifest
    
    public var isInstalled: Bool {
        switch self {
        case .notInstalled: return false
        case .installedWithManifest, .installedManual: return true
        }
    }
}

public enum VersionCompatibility: Equatable, Hashable {
    case compatible(switchVersion: String, patchCoreVersion: String)
    case mismatch(switchVersion: String, patchCoreVersion: String)
    case patchVersionUnspecified(switchVersion: String)
    case switchVersionUnknown(patchCoreVersion: String)
    case gameNotInstalled
    case deviceDisconnected
    
    public var isCompatibleWithoutWarning: Bool {
        switch self {
        case .compatible, .patchVersionUnspecified, .switchVersionUnknown:
            return true
        case .mismatch, .gameNotInstalled, .deviceDisconnected:
            return false
        }
    }
}

public struct Patch: Identifiable, Hashable {
    public var id: String { titleId }
    public let name: String
    public let normalizedName: String
    public let titleId: String       // Uppercase 16-char hex
    public let url: String
    public let translator: String
    public let patchVersion: String
    public let size: String
    public let originalIndex: Int
    public let sizeBytes: Int64
    
    public var isFavorited: Bool = false
    public var installState: PatchInstallState = .notInstalled
    public var gameInstalledOnSwitch: Bool = false
    public var switchGameVersion: String? = nil
    public var switchRawVersion: Int? = nil
    public var switchDlcCount: Int = 0
    public var compatibility: VersionCompatibility = .deviceDisconnected
    
    public init(
        name: String,
        normalizedName: String,
        titleId: String,
        url: String,
        translator: String,
        patchVersion: String,
        size: String,
        originalIndex: Int,
        sizeBytes: Int64,
        isFavorited: Bool = false
    ) {
        self.name = name
        self.normalizedName = normalizedName
        self.titleId = titleId
        self.url = url
        self.translator = translator
        self.patchVersion = patchVersion
        self.size = size
        self.originalIndex = originalIndex
        self.sizeBytes = sizeBytes
        self.isFavorited = isFavorited
    }
}
