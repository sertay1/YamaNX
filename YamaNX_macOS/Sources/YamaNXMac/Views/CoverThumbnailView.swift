import SwiftUI
import AppKit

/// Disk + NSCache cover loader so game covers load smoothly and persist across launches.
public actor CoverImageLoader {
    public static let shared = CoverImageLoader()
    
    private let memoryCache = NSCache<NSString, NSImage>()
    private let cacheDir: URL
    private var inFlight: [String: Task<NSImage?, Never>] = [:]
    
    private init() {
        let base = FileManager.default.urls(for: .cachesDirectory, in: .userDomainMask).first
            ?? FileManager.default.temporaryDirectory
        let dir = base.appendingPathComponent("YamaNXCovers", isDirectory: true)
        try? FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        self.cacheDir = dir
        memoryCache.countLimit = 400
    }
    
    public func image(for titleId: String) async -> NSImage? {
        let key = titleId.uppercased() as NSString
        if let mem = memoryCache.object(forKey: key) {
            return mem
        }
        
        let diskURL = cacheDir.appendingPathComponent("\(titleId.uppercased()).jpg")
        if FileManager.default.fileExists(atPath: diskURL.path),
           let diskData = try? Data(contentsOf: diskURL),
           diskData.count > 1000,
           let img = NSImage(data: diskData) {
            memoryCache.setObject(img, forKey: key)
            return img
        }
        
        if let existingTask = inFlight[titleId.uppercased()] {
            return await existingTask.value
        }
        
        let task = Task<NSImage?, Never> {
            let tid = titleId.uppercased()
            let urls = [
                "https://raw.githubusercontent.com/sertay1/YamaNX-Covers/main/\(tid).jpg",
                "https://art.gametdb.com/switch/coverM/US/\(tid).jpg",
                "https://art.gametdb.com/switch/coverM/EN/\(tid).jpg"
            ]
            for raw in urls {
                guard let url = URL(string: raw) else { continue }
                if let (data, resp) = try? await URLSession.shared.data(from: url),
                   let http = resp as? HTTPURLResponse,
                   http.statusCode == 200,
                   data.count > 1000,
                   let img = NSImage(data: data) {
                    try? data.write(to: diskURL, options: .atomic)
                    return img
                }
            }
            return nil
        }
        
        inFlight[titleId.uppercased()] = task
        let result = await task.value
        inFlight.removeValue(forKey: titleId.uppercased())
        if let result {
            memoryCache.setObject(result, forKey: key)
        }
        return result
    }
}

public struct CoverThumbnailView: View {
    public let titleId: String
    @State private var nsImage: NSImage? = nil
    
    public init(titleId: String) {
        self.titleId = titleId
    }
    
    public var body: some View {
        ZStack {
            RoundedRectangle(cornerRadius: 8, style: .continuous)
                .fill(Color.white.opacity(0.06))
            
            if let nsImage {
                Image(nsImage: nsImage)
                    .resizable()
                    .scaledToFill()
            } else {
                Image(systemName: "gamecontroller.fill")
                    .font(.system(size: 18))
                    .foregroundStyle(.secondary)
            }
        }
        .frame(width: 52, height: 72)
        .clipShape(RoundedRectangle(cornerRadius: 8, style: .continuous))
        .overlay(
            RoundedRectangle(cornerRadius: 8, style: .continuous)
                .stroke(Color.white.opacity(0.10), lineWidth: 1)
        )
        .task(id: titleId) {
            nsImage = await CoverImageLoader.shared.image(for: titleId)
        }
    }
}
