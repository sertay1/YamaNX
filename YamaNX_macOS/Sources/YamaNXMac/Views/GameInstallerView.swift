import SwiftUI
import UniformTypeIdentifiers

public struct GameInstallerView: View {
    @ObservedObject public var viewModel: MacAppViewModel
    @State private var isDropTargeted: Bool = false
    
    public init(viewModel: MacAppViewModel) {
        self.viewModel = viewModel
    }
    
    public var body: some View {
        VStack(spacing: 0) {
            if viewModel.gameQueue.isEmpty {
                emptyDropZone
            } else {
                queueToolbar
                Divider()
                
                if !viewModel.matchedPatchesForQueue.isEmpty {
                    matchedTurkishPatchBanner
                    Divider()
                }
                
                ScrollView {
                    LazyVStack(spacing: 8) {
                        ForEach(viewModel.gameQueue) { item in
                            packageRow(item)
                        }
                    }
                    .padding(.horizontal, 18)
                    .padding(.vertical, 14)
                }
                
                Divider()
                bottomInstallFooter
            }
        }
        .onDrop(of: [.fileURL], isTargeted: $isDropTargeted) { providers in
            handleFileDrop(providers: providers)
        }
    }
    
    // MARK: - Empty Drop Zone
    
    private var emptyDropZone: some View {
        VStack(spacing: 16) {
            ZStack {
                Circle()
                    .fill(Color.cyan.opacity(0.14))
                    .frame(width: 78, height: 78)
                Image(systemName: "externaldrive.fill.badge.plus")
                    .font(.system(size: 34))
                    .foregroundStyle(.cyan)
            }
            
            Text("Switch Oyun Klasörünü veya Paketlerini Seçin")
                .font(.system(size: 18, weight: .bold))
            
            Text("İçinde .nsp, .nsz, .xci veya .xcz bulunan bir oyun klasörünü buraya sürükleyin ya da aşağıdan seçin.\nAna Oyun, Güncelleme (Update) ve DLC paketleri otomatik tanınıp doğru sırayla DBI üzerinden Switch'e kurulur.")
                .font(.system(size: 13))
                .foregroundStyle(.secondary)
                .multilineTextAlignment(.center)
                .frame(maxWidth: 560)
            
            HStack(spacing: 12) {
                Button {
                    viewModel.pickGameFolderOrFiles()
                } label: {
                    Label("Oyun Klasörü / Paket Seç...", systemImage: "folder.badge.plus")
                        .font(.system(size: 13.5, weight: .semibold))
                        .padding(.horizontal, 14)
                        .padding(.vertical, 7)
                }
                .buttonStyle(.borderedProminent)
                .tint(.cyan)
            }
            .padding(.top, 4)
            
            HStack(spacing: 18) {
                featureChip(icon: "1.circle.fill", text: "1. Ana Oyun → 2. Update → 3. DLC Sıralaması")
                featureChip(icon: "bolt.horizontal.fill", text: "DBI MicroSD / NAND Doğrudan Kurulum")
                featureChip(icon: "character.bubble.fill", text: "Eşleşen Türkçe Yamayı Otomatik Kurma")
            }
            .padding(.top, 10)
        }
        .frame(maxWidth: .infinity, maxHeight: .infinity)
        .padding(28)
        .background(
            RoundedRectangle(cornerRadius: 16, style: .continuous)
                .strokeBorder(
                    isDropTargeted ? Color.cyan : Color.white.opacity(0.14),
                    style: StrokeStyle(lineWidth: isDropTargeted ? 2.5 : 1.5, dash: [8, 6])
                )
                .background(
                    RoundedRectangle(cornerRadius: 16, style: .continuous)
                        .fill(isDropTargeted ? Color.cyan.opacity(0.08) : Color.white.opacity(0.02))
                )
                .padding(22)
        )
    }
    
    private func featureChip(icon: String, text: String) -> some View {
        HStack(spacing: 6) {
            Image(systemName: icon)
                .foregroundStyle(.cyan)
            Text(text)
                .foregroundStyle(.secondary)
        }
        .font(.system(size: 11.5))
    }
    
    // MARK: - Queue Top Toolbar
    
    private var queueToolbar: some View {
        HStack(spacing: 12) {
            VStack(alignment: .leading, spacing: 2) {
                Text("Kurulum Kuyruğu (\(viewModel.selectedQueueCount)/\(viewModel.gameQueue.count) paket seçili)")
                    .font(.system(size: 13.5, weight: .semibold))
                Text("Toplam Kurulacak Boyut: \(viewModel.formattedSelectedQueueSize)")
                    .font(.system(size: 11.5))
                    .foregroundStyle(.secondary)
            }
            
            Spacer()
            
            HStack(spacing: 6) {
                Text("Hedef:")
                    .font(.system(size: 12))
                    .foregroundStyle(.secondary)
                Picker("", selection: $viewModel.gameInstallDestination) {
                    ForEach(GameInstallDestination.allCases) { dest in
                        Text(dest.rawValue).tag(dest)
                    }
                }
                .labelsHidden()
                .frame(width: 215)
                .disabled(viewModel.isBusyWithTransfer)
            }
            
            Button {
                viewModel.pickGameFolderOrFiles()
            } label: {
                Label("Ekle", systemImage: "plus")
                    .font(.system(size: 12.5, weight: .medium))
            }
            .buttonStyle(.bordered)
            .disabled(viewModel.isBusyWithTransfer)
            
            Button(role: .destructive) {
                viewModel.clearGameQueue()
            } label: {
                Label("Temizle", systemImage: "trash")
                    .font(.system(size: 12.5, weight: .medium))
            }
            .buttonStyle(.bordered)
            .disabled(viewModel.isBusyWithTransfer)
        }
        .padding(.horizontal, 18)
        .padding(.vertical, 10)
        .background(Color.white.opacity(0.02))
    }
    
    // MARK: - Auto-Detected Matching Turkish Patch Banner
    
    private var matchedTurkishPatchBanner: some View {
        let patches = viewModel.matchedPatchesForQueue
        return HStack(spacing: 12) {
            if let first = patches.first {
                CoverThumbnailView(titleId: first.titleId)
                    .scaleEffect(0.76)
                    .frame(width: 40, height: 55)
            }
            
            VStack(alignment: .leading, spacing: 4) {
                HStack(spacing: 6) {
                    Image(systemName: "sparkles")
                        .foregroundStyle(.cyan)
                    Text(patches.count == 1
                         ? "YamaNX Arşivinde Türkçe Yaması Bulundu: \(patches[0].name)"
                         : "Seçilen Oyunlar İçin \(patches.count) Adet Türkçe Yama Bulundu!")
                        .font(.system(size: 13, weight: .semibold))
                        .foregroundStyle(.cyan)
                }
                
                if let p = patches.first {
                    Text("Çevirmen: \(p.translator) • Hedef Yama Sürümü: \(p.patchVersion.isEmpty ? "Belirtilmemiş" : p.patchVersion) • Yama Boyutu: \(p.size)")
                        .font(.system(size: 11.5))
                        .foregroundStyle(.secondary)
                }
                
                Toggle(
                    "Oyun ve ek paketlerin kurulumu biter bitmez sürümü doğrulayıp Türkçe yamayı otomatik kur",
                    isOn: $viewModel.autoInstallMatchingTurkishPatches
                )
                .toggleStyle(.checkbox)
                .font(.system(size: 12, weight: .medium))
                .disabled(viewModel.isBusyWithTransfer)
            }
            Spacer()
        }
        .padding(.horizontal, 18)
        .padding(.vertical, 10)
        .background(Color.cyan.opacity(0.10))
    }
    
    // MARK: - Single Package Row
    
    private func packageRow(_ item: SwitchGamePackageItem) -> some View {
        HStack(spacing: 12) {
            Button {
                viewModel.toggleQueueItem(item.id)
            } label: {
                Image(systemName: item.isSelected ? "checkmark.square.fill" : "square")
                    .font(.system(size: 16))
                    .foregroundStyle(item.isSelected ? Color.cyan : Color.secondary)
            }
            .buttonStyle(.plain)
            .disabled(viewModel.isInstallingGameQueue)
            
            kindBadge(item.kind)
            
            VStack(alignment: .leading, spacing: 4) {
                HStack(spacing: 8) {
                    Text(item.fileName)
                        .font(.system(size: 13.5, weight: .semibold))
                        .foregroundStyle(item.isSelected ? .primary : .secondary)
                        .lineLimit(1)
                    
                    Text(".\(item.fileExtension.uppercased())")
                        .font(.system(size: 10, weight: .bold, design: .monospaced))
                        .padding(.horizontal, 5)
                        .padding(.vertical, 1.5)
                        .background(Color.white.opacity(0.09))
                        .clipShape(RoundedRectangle(cornerRadius: 4))
                        .foregroundStyle(.secondary)
                }
                
                HStack(spacing: 8) {
                    if let tid = item.packageTitleId {
                        Text(tid)
                            .font(.system(size: 11, design: .monospaced))
                            .foregroundStyle(.secondary)
                    }
                    if let dispVer = item.displayVersion {
                        Text("Sürüm: v\(dispVer)")
                            .font(.system(size: 11.5, weight: .medium))
                            .foregroundStyle(.cyan)
                    } else if let rawVer = item.rawVersion {
                        Text("Build: v\(rawVer)")
                            .font(.system(size: 11.5))
                            .foregroundStyle(.secondary)
                    }
                    Text("•")
                        .foregroundStyle(.secondary)
                    Text(item.formattedSize)
                        .font(.system(size: 11.5, weight: .medium))
                        .foregroundStyle(.secondary)
                    
                    if let note = item.note {
                        Text("• \(note)")
                            .font(.system(size: 11))
                            .foregroundStyle(.orange)
                            .lineLimit(1)
                    }
                }
            }
            
            Spacer()
            
            packageStatusView(item.status)
            
            if !viewModel.isInstallingGameQueue {
                Button {
                    viewModel.removeQueueItem(item.id)
                } label: {
                    Image(systemName: "xmark.circle.fill")
                        .foregroundStyle(.secondary.opacity(0.7))
                }
                .buttonStyle(.plain)
                .help("Kuyruktan Çıkar")
            }
        }
        .padding(.horizontal, 13)
        .padding(.vertical, 10)
        .background(
            RoundedRectangle(cornerRadius: 10, style: .continuous)
                .fill(Color.white.opacity(item.isSelected ? 0.05 : 0.02))
        )
        .overlay(
            RoundedRectangle(cornerRadius: 10, style: .continuous)
                .stroke(Color.white.opacity(0.07), lineWidth: 1)
        )
    }
    
    private func kindBadge(_ kind: SwitchPackageKind) -> some View {
        let color: Color = {
            switch kind {
            case .baseGame: return .blue
            case .update: return .purple
            case .dlc: return .teal
            }
        }()
        return Text(kind.badgeLabel)
            .font(.system(size: 11, weight: .semibold))
            .foregroundStyle(color)
            .frame(width: 132)
            .padding(.vertical, 4)
            .background(color.opacity(0.16))
            .clipShape(RoundedRectangle(cornerRadius: 6, style: .continuous))
    }
    
    @ViewBuilder
    private func packageStatusView(_ status: PackageInstallStatus) -> some View {
        switch status {
        case .pending:
            EmptyView()
        case .installing(let frac, let speed):
            VStack(alignment: .trailing, spacing: 3) {
                ProgressView(value: frac, total: 1.0)
                    .frame(width: 120)
                    .tint(.cyan)
                Text(String(format: "%%%d • %.1f MB/sn", Int(frac * 100), speed / (1024.0 * 1024.0)))
                    .font(.system(size: 10.5, design: .monospaced))
                    .foregroundStyle(.cyan)
            }
        case .completed:
            Label("Kuruldu", systemImage: "checkmark.circle.fill")
                .font(.system(size: 12, weight: .semibold))
                .foregroundStyle(.green)
        case .skipped(let reason):
            Text(reason)
                .font(.system(size: 11.5))
                .foregroundStyle(.secondary)
        case .failed:
            Label("Hata", systemImage: "exclamationmark.triangle.fill")
                .font(.system(size: 12, weight: .semibold))
                .foregroundStyle(.red)
        }
    }
    
    // MARK: - Bottom Install Bar
    
    private var bottomInstallFooter: some View {
        HStack(spacing: 14) {
            if viewModel.isInstallingGameQueue {
                VStack(alignment: .leading, spacing: 5) {
                    ProgressView(value: viewModel.overallQueueProgress, total: 1.0)
                        .tint(.cyan)
                    HStack {
                        Text(viewModel.overallQueueStatusText)
                            .font(.system(size: 12))
                            .foregroundStyle(.secondary)
                            .lineLimit(1)
                        Spacer()
                        Text("Toplam: %\(Int(viewModel.overallQueueProgress * 100))")
                            .font(.system(size: 12, weight: .semibold, design: .monospaced))
                            .foregroundStyle(.cyan)
                    }
                }
                
                Button(role: .destructive) {
                    viewModel.cancelActiveTransfer()
                } label: {
                    Label("İptal Et", systemImage: "stop.circle.fill")
                        .font(.system(size: 13, weight: .semibold))
                        .padding(.horizontal, 10)
                        .padding(.vertical, 6)
                }
                .buttonStyle(.bordered)
            } else {
                VStack(alignment: .leading, spacing: 2) {
                    Text("Kurulum Sırası: 1. Ana Oyun → 2. Güncelleme (Update) → 3. DLC Paketleri")
                        .font(.system(size: 12, weight: .medium))
                    Text("DBI MTP üzerinden doğrudan Switch hafızasına kurulur; SD kartta ekstra geçici kopya alanı gerekmez.")
                        .font(.system(size: 11))
                        .foregroundStyle(.secondary)
                }
                
                Spacer()
                
                let willAlsoPatch = viewModel.autoInstallMatchingTurkishPatches && !viewModel.matchedPatchesForQueue.isEmpty
                Button {
                    viewModel.startGameQueueInstallation()
                } label: {
                    HStack(spacing: 7) {
                        Image(systemName: "bolt.horizontal.circle.fill")
                        Text(willAlsoPatch
                             ? "Oyun + Ek Paketler + Türkçe Yamayı Kur (\(viewModel.selectedQueueCount) Paket)"
                             : "Seçilen Paketleri Sırasıyla Switch'e Kur (\(viewModel.selectedQueueCount))")
                            .font(.system(size: 13.5, weight: .semibold))
                    }
                    .padding(.horizontal, 14)
                    .padding(.vertical, 8)
                }
                .buttonStyle(.borderedProminent)
                .tint(.cyan)
                .disabled(viewModel.selectedQueueCount == 0 || viewModel.isBusyWithTransfer)
            }
        }
        .padding(.horizontal, 18)
        .padding(.vertical, 12)
        .background(Color.white.opacity(0.03))
    }
    
    // MARK: - Drag & Drop Helper
    
    private func handleFileDrop(providers: [NSItemProvider]) -> Bool {
        guard !providers.isEmpty else { return false }
        let group = DispatchGroup()
        let lock = NSLock()
        var droppedURLs: [URL] = []
        
        for provider in providers where provider.hasItemConformingToTypeIdentifier(UTType.fileURL.identifier) {
            group.enter()
            provider.loadItem(forTypeIdentifier: UTType.fileURL.identifier, options: nil) { item, _ in
                defer { group.leave() }
                var resolved: URL? = nil
                if let data = item as? Data {
                    resolved = URL(dataRepresentation: data, relativeTo: nil)
                } else if let url = item as? URL {
                    resolved = url
                }
                if let url = resolved {
                    lock.lock()
                    droppedURLs.append(url)
                    lock.unlock()
                }
            }
        }
        
        group.notify(queue: .main) {
            if !droppedURLs.isEmpty {
                viewModel.addGamePackageURLs(droppedURLs, replaceExisting: false)
            }
        }
        return true
    }
}
