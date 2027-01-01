import SwiftUI

public struct PatchDetailSheet: View {
    public let patch: Patch
    @ObservedObject public var viewModel: AppViewModel
    public let onDismiss: () -> Void
    @Environment(\.openURL) private var openURL
    @State private var reviews: [PatchReview]? = nil
    
    public init(patch: Patch, viewModel: AppViewModel, onDismiss: @escaping () -> Void) {
        self.patch = patch
        self.viewModel = viewModel
        self.onDismiss = onDismiss
    }

    private var livePatch: Patch {
        viewModel.allPatches.first(where: { $0.titleId == patch.titleId }) ?? patch
    }
    
    private var isThisPatchDownloading: Bool {
        viewModel.downloadingPatchId == patch.titleId
    }
    
    private var isInstalled: Bool {
        viewModel.installedTitleIds.contains(patch.titleId)
    }
    
    private var isFavorited: Bool {
        viewModel.favorites.contains(patch.titleId)
    }
    
    private var toSwitch: Bool {
        viewModel.installTarget == .switchCable
    }
    
    private var progressTitle: String {
        if !viewModel.switchStatus.isEmpty { return viewModel.switchStatus }
        if viewModel.downloadProgress >= 0.75 {
            return "MeloNX'e Çıkartılıyor..."
        } else if viewModel.downloadProgress > 0.005 {
            return "İndiriliyor..."
        } else {
            return "Bağlanıyor & İndiriliyor..."
        }
    }
    
    public var body: some View {
        ZStack {
            Theme.bg.ignoresSafeArea()
            
            ScrollView {
                VStack(spacing: 20) {
                    // Header Image with dismiss button
                    ZStack(alignment: .topTrailing) {
                        Color.white.opacity(0.05)
                            .aspectRatio(16/9, contentMode: .fit)
                            .frame(maxHeight: 280)
                            .overlay(PatchCoverImage(patch: patch, iconSize: 38))
                            .clipShape(RoundedRectangle(cornerRadius: 24))
                            .overlay(
                                LinearGradient(
                                    colors: [Color.clear, Theme.bg],
                                    startPoint: .center,
                                    endPoint: .bottom
                                )
                            )
                        
                        Button(action: onDismiss) {
                            Image(systemName: "xmark")
                                .font(.system(size: 14, weight: .bold))
                                .foregroundColor(.white)
                                .padding(10)
                                .background(Color.black.opacity(0.6))
                                .clipShape(Circle())
                        }
                        .padding(16)
                    }
                    
                    // Title & Star
                    HStack(alignment: .top) {
                        VStack(alignment: .leading, spacing: 6) {
                            Text(patch.name)
                                .font(.system(size: 22, weight: .bold))
                                .foregroundColor(.white)
                            
                            HStack(spacing: 8) {
                                Text("Title ID: \(patch.titleId)")
                                    .font(.system(size: 13, weight: .semibold, design: .monospaced))
                                    .foregroundColor(Theme.neonCyan)
                                
                                Button {
                                    UIPasteboard.general.string = patch.titleId
                                    viewModel.showToast("Title ID kopyalandı!")
                                } label: {
                                    Image(systemName: "doc.on.doc")
                                        .font(.system(size: 11))
                                        .foregroundColor(Theme.neonCyan)
                                }
                            }
                        }
                        
                        Spacer()
                        
                        Button {
                            viewModel.toggleFavorite(titleId: patch.titleId)
                        } label: {
                            Image(systemName: isFavorited ? "star.fill" : "star")
                                .font(.system(size: 20, weight: .bold))
                                .foregroundColor(isFavorited ? Theme.yellow : .white)
                                .padding(12)
                                .background(Theme.cardHover)
                                .clipShape(Circle())
                        }
                    }
                    .padding(.horizontal, 20)
                    
                    // Metadata Grid
                    HStack(spacing: 12) {
                        MetaBox(title: "Çevirmen", value: patch.yapimci, icon: "person.fill")
                        MetaBox(title: "Sürüm", value: patch.patchVersion, icon: "tag.fill")
                        MetaBox(title: "Boyut", value: patch.size, icon: "internaldrive.fill")
                    }
                    .padding(.horizontal, 20)
                    
                    // Optional Patch Description / Note Box
                    if !patch.description.isEmpty {
                        VStack(alignment: .leading, spacing: 6) {
                            HStack(spacing: 6) {
                                Image(systemName: "note.text")
                                    .font(.system(size: 12, weight: .bold))
                                    .foregroundColor(Theme.yellow)
                                Text("Not / Açıklama")
                                    .font(.system(size: 12, weight: .bold))
                                    .foregroundColor(Theme.yellow)
                            }
                            Text(patch.description)
                                .font(.system(size: 13))
                                .foregroundColor(.white)
                                .lineSpacing(3)
                                .fixedSize(horizontal: false, vertical: true)
                        }
                        .frame(maxWidth: .infinity, alignment: .leading)
                        .padding(14)
                        .background(Theme.yellow.opacity(0.08))
                        .clipShape(RoundedRectangle(cornerRadius: 14))
                        .overlay(
                            RoundedRectangle(cornerRadius: 14)
                                .stroke(Theme.yellow.opacity(0.35), lineWidth: 1)
                        )
                        .padding(.horizontal, 20)
                    }
                    
                    // Güncelleme notları
                    if let notes = viewModel.updateNotes[patch.titleId], !notes.isEmpty {
                        UpdateNotesCard(notes: notes)
                            .id(patch.titleId)
                            .padding(.horizontal, 20)
                    }
                    
                    // Kurulum hedefi
                    InstallTargetPicker(viewModel: viewModel)
                        .padding(.horizontal, 20)
                    
                    // MeloNX Status Box
                    if !toSwitch {
                    HStack(spacing: 12) {
                        Circle()
                            .fill(isInstalled ? Theme.green : Theme.primaryRed)
                            .frame(width: 10, height: 10)
                        
                        Text(isInstalled ? "MeloNX'te Kurulu" : "MeloNX'te Kurulu Değil")
                            .font(.system(size: 14, weight: .semibold))
                            .foregroundColor(.white)
                        
                        Spacer()
                        
                        if !viewModel.isMeloNXConnected {
                            Text("Klasör Seçilmedi")
                                .font(.system(size: 12))
                                .foregroundColor(Theme.yellow)
                        }
                    }
                    .padding(16)
                    .yxCardStyle(radius: 16)
                    .padding(.horizontal, 20)
                    }
                    
                    // Download / Progress Section
                    if isThisPatchDownloading {
                        VStack(spacing: 10) {
                            HStack(spacing: 8) {
                                if viewModel.downloadProgress <= 0.005 {
                                    ProgressView()
                                        .tint(Theme.primaryRed)
                                        .scaleEffect(0.85)
                                }
                                Text(progressTitle)
                                    .font(.system(size: 13, weight: .semibold))
                                    .foregroundColor(Theme.textMuted)
                                Spacer()
                                if viewModel.downloadProgress > 0.005 {
                                    Text("\(Int(viewModel.downloadProgress * 100))%")
                                        .font(.system(size: 13, weight: .bold))
                                        .foregroundColor(Theme.primaryRed)
                                }
                            }
                            
                            if viewModel.downloadProgress > 0.005 {
                                ProgressView(value: min(max(viewModel.downloadProgress, 0.0), 1.0))
                                    .tint(Theme.primaryRed)
                            } else {
                                IndeterminateBar()
                            }
                            
                            Button(role: .destructive) {
                                viewModel.cancelInstall()
                            } label: {
                                Text(toSwitch ? "İptal Et" : "İndirmeyi İptal Et")
                                    .font(.system(size: 13, weight: .bold))
                                    .frame(maxWidth: .infinity)
                                    .padding(.vertical, 8)
                                    .background(Color.red.opacity(0.14))
                                    .foregroundColor(.red)
                                    .clipShape(RoundedRectangle(cornerRadius: 10))
                            }
                        }
                        .padding(16)
                        .yxCardStyle(radius: 16)
                        .padding(.horizontal, 20)
                    }
                    
                    // Action Buttons
                    VStack(spacing: 12) {
                        if !isInstalled || toSwitch {
                            Button {
                                viewModel.install(patch: patch)
                            } label: {
                                HStack(spacing: 8) {
                                    if isThisPatchDownloading {
                                        ProgressView()
                                            .tint(.white)
                                        Text("Kuruluyor...")
                                            .font(.system(size: 16, weight: .bold))
                                    } else {
                                        Image(systemName: "arrow.down.circle.fill")
                                        Text(toSwitch ? "İndir ve Switch'e Kur" : "MeloNX'e Kur")
                                            .font(.system(size: 16, weight: .bold))
                                    }
                                }
                                .frame(maxWidth: .infinity)
                                .padding(.vertical, 16)
                                .background(isThisPatchDownloading ? Theme.primaryRed.opacity(0.6) : Theme.primaryRed)
                                .foregroundColor(.white)
                                .clipShape(RoundedRectangle(cornerRadius: 16))
                            }
                            .disabled(isThisPatchDownloading)
                        } else {
                            Button {
                                viewModel.uninstall(patch: patch)
                            } label: {
                                HStack {
                                    Image(systemName: "trash.fill")
                                    Text("Yamayı Kaldır")
                                        .font(.system(size: 16, weight: .bold))
                                }
                                .frame(maxWidth: .infinity)
                                .padding(.vertical, 16)
                                .background(Color.red.opacity(0.18))
                                .foregroundColor(.red)
                                .overlay(
                                    RoundedRectangle(cornerRadius: 16)
                                        .stroke(Color.red.opacity(0.4), lineWidth: 1)
                                )
                                .clipShape(RoundedRectangle(cornerRadius: 16))
                            }
                            .disabled(isThisPatchDownloading)
                        }
                    }
                    .padding(.horizontal, 20)

                    // Topluluk Puanları & Yorumları (Yalnızca Görüntüleme)
                    PatchReviewsCard(
                        ratingAvg: livePatch.ratingAvg,
                        ratingCount: livePatch.ratingCount,
                        reviews: reviews,
                        onOpenWeb: {
                            if let url = URL(string: "https://sertay1.github.io/YamaNX/") {
                                openURL(url)
                            }
                        }
                    )
                    .padding(.horizontal, 20)
                    .padding(.bottom, 30)
                }
                .frame(maxWidth: 640)
                .frame(maxWidth: .infinity)
            }
            .onAppear {
                viewModel.loadReviews(for: patch.titleId) { list in
                    reviews = list
                }
            }
            .onChange(of: patch.titleId) { newTid in
                reviews = nil
                viewModel.loadReviews(for: newTid) { list in
                    reviews = list
                }
            }
            
            // Sheet Toast Overlay (visible immediately without closing the sheet)
            if let msg = viewModel.toastMessage {
                VStack {
                    Spacer()
                    HStack(spacing: 8) {
                        Image(systemName: "bell.badge.fill")
                            .foregroundColor(Theme.primaryRed)
                        Text(msg)
                            .font(.system(size: 13, weight: .bold))
                            .foregroundColor(.white)
                            .multilineTextAlignment(.leading)
                    }
                    .padding(.horizontal, 18)
                    .padding(.vertical, 10)
                    .background(Color.black.opacity(0.9))
                    .clipShape(Capsule())
                    .overlay(Capsule().stroke(Theme.primaryRed, lineWidth: 1))
                    .padding(.horizontal, 20)
                    .padding(.bottom, 20)
                }
                .transition(.move(edge: .bottom).combined(with: .opacity))
            }
        }
    }
}

/// En yeni not açık durur, öncekiler dokununca açılır
private struct UpdateNotesCard: View {
    let notes: [UpdateNote]
    @State private var showOld = false

    var body: some View {
        VStack(alignment: .leading, spacing: 10) {
            HStack(spacing: 6) {
                Image(systemName: "arrow.triangle.2.circlepath")
                Text("Güncelleme Notları")
            }
            .font(.system(size: 12, weight: .bold))
            .foregroundColor(Theme.neonCyan)

            row(notes[0])

            if notes.count > 1 {
                Button {
                    withAnimation { showOld.toggle() }
                } label: {
                    Text(showOld ? "Önceki notları gizle" : "Önceki notlar (\(notes.count - 1))")
                        .font(.system(size: 12, weight: .bold))
                        .foregroundColor(Theme.textMuted)
                }
                if showOld {
                    ForEach(Array(notes.dropFirst().enumerated()), id: \.offset) { item in
                        row(item.element)
                    }
                }
            }
        }
        .frame(maxWidth: .infinity, alignment: .leading)
        .padding(14)
        .background(Theme.neonCyan.opacity(0.07))
        .clipShape(RoundedRectangle(cornerRadius: 14))
        .overlay(
            RoundedRectangle(cornerRadius: 14)
                .stroke(Theme.neonCyan.opacity(0.3), lineWidth: 1)
        )
    }

    private func row(_ note: UpdateNote) -> some View {
        VStack(alignment: .leading, spacing: 3) {
            HStack(alignment: .firstTextBaseline) {
                Text(note.version.isEmpty ? "Güncelleme" : note.version)
                    .font(.system(size: 13, weight: .bold))
                    .foregroundColor(.white)
                Spacer()
                Text(note.dateText)
                    .font(.system(size: 11))
                    .foregroundColor(Theme.textMuted)
            }
            Text(note.text)
                .font(.system(size: 13))
                .foregroundColor(.white)
                .lineSpacing(3)
                .fixedSize(horizontal: false, vertical: true)
        }
    }
}

private struct IndeterminateBar: View {
    @State private var animate: Bool = false
    
    var body: some View {
        GeometryReader { geo in
            let barWidth = max(geo.size.width * 0.35, 40)
            ZStack(alignment: .leading) {
                Capsule()
                    .fill(Color.white.opacity(0.1))
                Capsule()
                    .fill(Theme.primaryRed)
                    .frame(width: barWidth)
                    .offset(x: animate ? (geo.size.width - barWidth) : 0)
                    .animation(
                        .easeInOut(duration: 0.95).repeatForever(autoreverses: true),
                        value: animate
                    )
            }
        }
        .frame(height: 5)
        .onAppear {
            animate = true
        }
    }
}

private struct MetaBox: View {
    let title: String
    let value: String
    let icon: String
    
    var body: some View {
        VStack(alignment: .leading, spacing: 6) {
            HStack(spacing: 4) {
                Image(systemName: icon)
                    .font(.system(size: 11))
                    .foregroundColor(Theme.textMuted)
                Text(title)
                    .font(.system(size: 11, weight: .semibold))
                    .foregroundColor(Theme.textMuted)
            }
            Text(value)
                .font(.system(size: 13, weight: .bold))
                .foregroundColor(.white)
                .lineLimit(1)
        }
        .frame(maxWidth: .infinity, alignment: .leading)
        .padding(12)
        .yxCardStyle(radius: 14)
    }
}

private struct PatchReviewsCard: View {
    let ratingAvg: Double
    let ratingCount: Int
    let reviews: [PatchReview]?
    let onOpenWeb: () -> Void

    private func formatAgo(_ ts: Double) -> String {
        guard ts > 0 else { return "" }
        let diff = max(0, Int(Date().timeIntervalSince1970 - (ts / 1000.0)))
        if diff < 60 { return "az önce" }
        if diff < 3600 { return "\(diff / 60) dk önce" }
        if diff < 86400 { return "\(diff / 3600) sa önce" }
        if diff < 2592000 { return "\(diff / 86400) gün önce" }
        let df = DateFormatter()
        df.dateFormat = "dd.MM.yyyy"
        return df.string(from: Date(timeIntervalSince1970: ts / 1000.0))
    }

    var body: some View {
        VStack(alignment: .leading, spacing: 12) {
            HStack(spacing: 8) {
                Image(systemName: "star.fill")
                    .font(.system(size: 16))
                    .foregroundColor(Theme.yellow)
                Text(ratingCount > 0 ? String(format: "%.1f / 5", ratingAvg) : "Henüz puanlanmadı")
                    .font(.system(size: 15, weight: .heavy))
                    .foregroundColor(ratingCount > 0 ? Theme.yellow : Theme.textMuted)
                if ratingCount > 0 {
                    Text("\(ratingCount) değerlendirme")
                        .font(.system(size: 12))
                        .foregroundColor(Theme.textMuted)
                }
                Spacer()
            }

            Button(action: onOpenWeb) {
                HStack(spacing: 8) {
                    Text("Puan ve yorum yazmak için: sertay1.github.io/YamaNX")
                        .font(.system(size: 12, weight: .semibold))
                        .foregroundColor(.white)
                        .multilineTextAlignment(.leading)
                    Spacer()
                    Image(systemName: "arrow.up.right.square")
                        .font(.system(size: 14, weight: .semibold))
                        .foregroundColor(Theme.primaryRed)
                }
                .padding(.horizontal, 12)
                .padding(.vertical, 10)
                .background(Theme.primaryRed.opacity(0.12))
                .overlay(
                    RoundedRectangle(cornerRadius: 12)
                        .stroke(Theme.primaryRed.opacity(0.4), lineWidth: 1)
                )
                .clipShape(RoundedRectangle(cornerRadius: 12))
            }
            .buttonStyle(PlainButtonStyle())

            if let list = reviews {
                if list.isEmpty {
                    Text("Henüz yorum veya puan yok.")
                        .font(.system(size: 12))
                        .foregroundColor(Theme.textMuted)
                        .frame(maxWidth: .infinity, alignment: .center)
                        .padding(.vertical, 6)
                } else {
                    VStack(spacing: 8) {
                        ForEach(list) { rev in
                            VStack(alignment: .leading, spacing: 5) {
                                HStack(spacing: 6) {
                                    Text(rev.name)
                                        .font(.system(size: 13, weight: .bold))
                                        .foregroundColor(rev.isStaff ? Theme.green : .white)
                                        .lineLimit(1)
                                    if rev.isStaff {
                                        Text("✓ Geliştirici")
                                            .font(.system(size: 10, weight: .heavy))
                                            .foregroundColor(Theme.green)
                                            .padding(.horizontal, 6)
                                            .padding(.vertical, 2)
                                            .background(Theme.green.opacity(0.18))
                                            .clipShape(RoundedRectangle(cornerRadius: 5))
                                    }
                                    if rev.stars >= 1 && rev.stars <= 5 {
                                        Text(String(repeating: "★", count: rev.stars))
                                            .font(.system(size: 11))
                                            .foregroundColor(Theme.yellow)
                                    }
                                    Spacer()
                                    Text(rev.text.isEmpty ? "Sadece puan verdi" : formatAgo(rev.ts))
                                        .font(.system(size: 10.5))
                                        .foregroundColor(Theme.textMuted)
                                }
                                if !rev.text.isEmpty {
                                    Text(rev.text)
                                        .font(.system(size: 12.5))
                                        .foregroundColor(.white.opacity(0.88))
                                        .fixedSize(horizontal: false, vertical: true)
                                }
                            }
                            .padding(11)
                            .background(rev.isStaff ? Theme.green.opacity(0.08) : Theme.bg.opacity(0.65))
                            .overlay(
                                RoundedRectangle(cornerRadius: 12)
                                    .stroke(rev.isStaff ? Theme.green.opacity(0.45) : Theme.stroke, lineWidth: 1)
                            )
                            .clipShape(RoundedRectangle(cornerRadius: 12))
                        }
                    }
                }
            } else {
                Text("Yorumlar yükleniyor...")
                    .font(.system(size: 12))
                    .foregroundColor(Theme.textMuted)
                    .frame(maxWidth: .infinity, alignment: .center)
                    .padding(.vertical, 6)
            }
        }
        .padding(14)
        .yxCardStyle(radius: 16)
    }
}
