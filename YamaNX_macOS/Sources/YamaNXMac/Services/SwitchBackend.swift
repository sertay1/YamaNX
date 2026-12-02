import Foundation

public final class TransferCancellationToken: @unchecked Sendable {
    private let lock = NSLock()
    private var _isCancelled: Bool = false
    
    public init() {}
    
    public var isCancelled: Bool {
        lock.lock()
        defer { lock.unlock() }
        return _isCancelled
    }
    
    public func cancel() {
        lock.lock()
        _isCancelled = true
        lock.unlock()
    }
}

public struct StagedPatchFile {
    /// Relative to SD card root, using `/` separators, e.g. `atmosphere/contents/0100.../romfs/data.pak`
    public let sdRelativePath: String
    public let localURL: URL
    public let fileSize: UInt64
    
    /// Path formatted for `YamaNX_manifest.txt` (`sdmc:/atmosphere/...`)
    public var switchManifestPath: String {
        "sdmc:/\(sdRelativePath)"
    }
}

public struct StagedPatchBundle {
    public let titleId: String
    public let stagingRootURL: URL
    public let files: [StagedPatchFile]
    public let totalBytes: UInt64
}

public enum SwitchTransferError: Error, LocalizedError {
    case deviceNotConnected
    case sdStorageNotFound
    case mtpError(String)
    case ioError(String)
    case cancelled
    
    public var errorDescription: String? {
        switch self {
        case .deviceNotConnected:
            return "Switch bağlantısı bulunamadı. Lütfen DBI > Run MTP responder ekranının açık olduğundan emin olun."
        case .sdStorageNotFound:
            return "Switch üzerinde 'SD Card' deposu bulunamadı."
        case .mtpError(let msg):
            return msg
        case .ioError(let msg):
            return msg
        case .cancelled:
            return "İşlem iptal edildi."
        }
    }
}

public protocol SwitchBackend: AnyObject {
    var isConnected: Bool { get }
    func disconnect()
    func scanInventory(knownPatchTitleIds: Set<String>) async throws -> SwitchInventorySnapshot
    func installStagedBundle(
        _ bundle: StagedPatchBundle,
        cancellation: TransferCancellationToken,
        progress: @escaping @Sendable (Double, String) -> Void
    ) async throws
    func uninstallPatch(
        titleId: String,
        progress: @escaping @Sendable (String) -> Void
    ) async throws
    func installGamePackage(
        localURL: URL,
        remoteFileName: String,
        fileSize: UInt64,
        destination: GameInstallDestination,
        cancellation: TransferCancellationToken,
        progress: @escaping @Sendable (_ sentBytes: UInt64, _ totalBytes: UInt64, _ bytesPerSec: Double) -> Void
    ) async throws
}
