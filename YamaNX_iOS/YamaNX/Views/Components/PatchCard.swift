import SwiftUI

public struct PatchCoverImage: View {
    public let patch: Patch
    public var iconSize: CGFloat = 28
    @State private var useFallback: Bool = false

    public init(patch: Patch, iconSize: CGFloat = 28) {
        self.patch = patch
        self.iconSize = iconSize
    }

    private var activeURL: URL? {
        if !useFallback, let hd = patch.hdCoverURL {
            return hd
        }
        return patch.fallbackCoverURL
    }

    public var body: some View {
        AsyncImage(url: activeURL) { phase in
            switch phase {
            case .success(let image):
                image
                    .resizable()
                    .scaledToFill()
            case .failure(_):
                Color.clear
                    .onAppear {
                        if !useFallback && patch.hdCoverURL != nil {
                            useFallback = true
                        }
                    }
                    .overlay(
                        Image(systemName: "gamecontroller.fill")
                            .font(.system(size: iconSize))
                            .foregroundColor(Theme.textMuted.opacity(0.35))
                    )
            case .empty:
                Image(systemName: "gamecontroller.fill")
                    .font(.system(size: iconSize))
                    .foregroundColor(Theme.textMuted.opacity(0.35))
            @unknown default:
                EmptyView()
            }
        }
        .id(activeURL?.absoluteString ?? patch.titleId)
    }
}

public struct PatchCard: View {
    public let patch: Patch
    public let onSelect: () -> Void
    public let onToggleFavorite: () -> Void
    
    public init(patch: Patch, onSelect: @escaping () -> Void, onToggleFavorite: @escaping () -> Void) {
        self.patch = patch
        self.onSelect = onSelect
        self.onToggleFavorite = onToggleFavorite
    }
    
    public var body: some View {
        Button(action: onSelect) {
            VStack(alignment: .leading, spacing: 0) {
                // Cover Image (locked 16:9 container so grid heights never shift)
                ZStack(alignment: .topTrailing) {
                    Color.white.opacity(0.05)
                        .aspectRatio(16/9, contentMode: .fit)
                        .overlay(PatchCoverImage(patch: patch, iconSize: 28))
                        .clipped()
                    
                    // Favorite Star Button
                    Button(action: onToggleFavorite) {
                        Image(systemName: patch.isFavorited ? "star.fill" : "star")
                            .font(.system(size: 14, weight: .bold))
                            .foregroundColor(patch.isFavorited ? Theme.yellow : .white)
                            .padding(8)
                            .background(Color.black.opacity(0.65))
                            .clipShape(Circle())
                    }
                    .padding(8)
                    
                    // Installed & Rating Badges
                    if patch.isInstalled || patch.ratingCount > 0 {
                        VStack {
                            Spacer()
                            HStack {
                                if patch.isInstalled {
                                    HStack(spacing: 4) {
                                        Circle()
                                            .fill(Theme.green)
                                            .frame(width: 6, height: 6)
                                        Text("Yüklü")
                                            .font(.system(size: 11, weight: .bold))
                                            .foregroundColor(.white)
                                    }
                                    .padding(.horizontal, 8)
                                    .padding(.vertical, 4)
                                    .background(Color.black.opacity(0.75))
                                    .clipShape(Capsule())
                                }
                                Spacer()
                                if patch.ratingCount > 0 {
                                    HStack(spacing: 3) {
                                        Image(systemName: "star.fill")
                                            .font(.system(size: 9))
                                            .foregroundColor(Theme.yellow)
                                        Text(String(format: "%.1f", patch.ratingAvg))
                                            .font(.system(size: 10, weight: .heavy))
                                            .foregroundColor(Theme.yellow)
                                    }
                                    .padding(.horizontal, 7)
                                    .padding(.vertical, 3)
                                    .background(Color.black.opacity(0.78))
                                    .overlay(Capsule().stroke(Theme.yellow.opacity(0.45), lineWidth: 1))
                                    .clipShape(Capsule())
                                }
                            }
                            .padding(8)
                        }
                    }
                }
                
                // Info Section
                VStack(alignment: .leading, spacing: 6) {
                    Text(patch.name)
                        .font(.system(size: 14, weight: .bold))
                        .foregroundColor(.white)
                        .lineLimit(1)
                    
                    HStack {
                        Text(patch.yapimci)
                            .font(.system(size: 12))
                            .foregroundColor(Theme.textMuted)
                            .lineLimit(1)
                        Spacer()
                        if !patch.size.isEmpty && patch.size != "Bilinmiyor" {
                            Text(patch.size)
                                .font(.system(size: 11, weight: .semibold))
                                .foregroundColor(Theme.neonCyan)
                                .padding(.horizontal, 6)
                                .padding(.vertical, 2)
                                .background(Theme.neonCyan.opacity(0.12))
                                .clipShape(RoundedRectangle(cornerRadius: 6))
                        }
                    }
                }
                .padding(12)
            }
            .yxCardStyle(radius: 16)
        }
        .buttonStyle(PlainButtonStyle())
    }
}

public struct FeaturedCard: View {
    public let patch: Patch
    public var width: CGFloat = 260
    public let onSelect: () -> Void
    
    private var cardHeight: CGFloat {
        width * 9.0 / 16.0
    }
    
    public init(patch: Patch, width: CGFloat = 260, onSelect: @escaping () -> Void) {
        self.patch = patch
        self.width = width
        self.onSelect = onSelect
    }
    
    public var body: some View {
        Button(action: onSelect) {
            ZStack(alignment: .bottomLeading) {
                Color.white.opacity(0.06)
                    .frame(width: width, height: cardHeight)
                    .overlay(PatchCoverImage(patch: patch, iconSize: 26))
                    .clipped()
                
                // Gradient Shadow
                LinearGradient(
                    colors: [Color.clear, Color.black.opacity(0.85)],
                    startPoint: .center,
                    endPoint: .bottom
                )
                
                // Badges & Title
                VStack(alignment: .leading, spacing: 4) {
                    HStack(spacing: 6) {
                        Text("YENİ")
                            .font(.system(size: 9, weight: .black))
                            .foregroundColor(.white)
                            .padding(.horizontal, 6)
                            .padding(.vertical, 3)
                            .background(Theme.primaryRed)
                            .clipShape(Capsule())
                        
                        if patch.isInstalled {
                            Text("YÜKLÜ")
                                .font(.system(size: 9, weight: .bold))
                                .foregroundColor(.white)
                                .padding(.horizontal, 6)
                                .padding(.vertical, 3)
                                .background(Theme.green)
                                .clipShape(Capsule())
                        }
                        
                        if patch.ratingCount > 0 {
                            HStack(spacing: 2) {
                                Image(systemName: "star.fill")
                                    .font(.system(size: 8))
                                    .foregroundColor(Theme.yellow)
                                Text(String(format: "%.1f", patch.ratingAvg))
                                    .font(.system(size: 9, weight: .heavy))
                                    .foregroundColor(Theme.yellow)
                            }
                            .padding(.horizontal, 6)
                            .padding(.vertical, 3)
                            .background(Color.black.opacity(0.75))
                            .overlay(Capsule().stroke(Theme.yellow.opacity(0.5), lineWidth: 1))
                            .clipShape(Capsule())
                        }
                    }
                    
                    Text(patch.name)
                        .font(.system(size: 13, weight: .bold))
                        .foregroundColor(.white)
                        .lineLimit(1)
                }
                .padding(10)
            }
            .frame(width: width, height: cardHeight)
            .yxCardStyle(radius: 16)
        }
        .buttonStyle(PlainButtonStyle())
    }
}
