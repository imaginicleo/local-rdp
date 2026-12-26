import Foundation
import Metal
import MetalKit
import CoreVideo

final class MetalVideoRenderer: NSObject, MTKViewDelegate {
    private let device: MTLDevice
    private let commandQueue: MTLCommandQueue
    private let pipelineState: MTLRenderPipelineState
    private var textureCache: CVMetalTextureCache?
    private let lock = NSLock()
    private var latestBuffer: CVPixelBuffer?

    private static let shaderSource = """
    #include <metal_stdlib>
    using namespace metal;

    struct VSOut {
        float4 pos [[position]];
        float2 uv;
    };

    vertex VSOut vs_main(uint vid [[vertex_id]]) {
        VSOut o;
        float2 uv = float2((vid << 1) & 2, vid & 2);
        o.pos = float4(uv * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
        o.uv = uv;
        return o;
    }

    fragment float4 fs_main(VSOut in [[stage_in]],
                            texture2d<float> yTex [[texture(0)]],
                            texture2d<float> uvTex [[texture(1)]]) {
        constexpr sampler s(filter::linear, address::clamp_to_edge);
        float y  = (yTex.sample(s, in.uv).r - (16.0/255.0)) * (255.0/219.0);
        float2 uv = uvTex.sample(s, in.uv).rg - float2(128.0/255.0);
        float cb = uv.x * (255.0/224.0);
        float cr = uv.y * (255.0/224.0);
        float r = saturate(y + 1.5748 * cr);
        float g = saturate(y - 0.187324 * cb - 0.468124 * cr);
        float b = saturate(y + 1.8556 * cb);
        return float4(r, g, b, 1.0);
    }
    """

    init?(mtkView: MTKView) {
        guard let dev = MTLCreateSystemDefaultDevice(),
              let q = dev.makeCommandQueue() else { return nil }
        device = dev
        commandQueue = q
        mtkView.device = dev
        mtkView.colorPixelFormat = .bgra8Unorm
        mtkView.framebufferOnly = true
        mtkView.isPaused = true
        mtkView.enableSetNeedsDisplay = false

        guard let lib = try? dev.makeLibrary(source: Self.shaderSource, options: nil),
              let vf = lib.makeFunction(name: "vs_main"),
              let ff = lib.makeFunction(name: "fs_main") else { return nil }

        let desc = MTLRenderPipelineDescriptor()
        desc.vertexFunction = vf
        desc.fragmentFunction = ff
        desc.colorAttachments[0].pixelFormat = mtkView.colorPixelFormat
        guard let ps = try? dev.makeRenderPipelineState(descriptor: desc) else { return nil }
        pipelineState = ps

        CVMetalTextureCacheCreate(kCFAllocatorDefault, nil, dev, nil, &textureCache)
        super.init()
        mtkView.delegate = self
    }

    func updateFrame(_ pb: CVPixelBuffer, in view: MTKView) {
        lock.lock(); latestBuffer = pb; lock.unlock()
        DispatchQueue.main.async { view.draw() }
    }

    func mtkView(_ view: MTKView, drawableSizeWillChange size: CGSize) {}

    func draw(in view: MTKView) {
        lock.lock(); let pb = latestBuffer; lock.unlock()
        guard let pb = pb, let cache = textureCache,
              let drawable = view.currentDrawable,
              let rpd = view.currentRenderPassDescriptor,
              let cmd = commandQueue.makeCommandBuffer() else { return }

        let wY = CVPixelBufferGetWidthOfPlane(pb, 0)
        let hY = CVPixelBufferGetHeightOfPlane(pb, 0)
        let wUV = CVPixelBufferGetWidthOfPlane(pb, 1)
        let hUV = CVPixelBufferGetHeightOfPlane(pb, 1)

        var yTexRef: CVMetalTexture?
        var uvTexRef: CVMetalTexture?
        CVMetalTextureCacheCreateTextureFromImage(kCFAllocatorDefault, cache, pb, nil, .r8Unorm, wY, hY, 0, &yTexRef)
        CVMetalTextureCacheCreateTextureFromImage(kCFAllocatorDefault, cache, pb, nil, .rg8Unorm, wUV, hUV, 1, &uvTexRef)
        guard let yRef = yTexRef, let uvRef = uvTexRef,
              let yTex = CVMetalTextureGetTexture(yRef),
              let uvTex = CVMetalTextureGetTexture(uvRef),
              let enc = cmd.makeRenderCommandEncoder(descriptor: rpd) else { return }

        enc.setRenderPipelineState(pipelineState)
        enc.setFragmentTexture(yTex, index: 0)
        enc.setFragmentTexture(uvTex, index: 1)
        enc.drawPrimitives(type: .triangle, vertexStart: 0, vertexCount: 3)
        enc.endEncoding()
        cmd.present(drawable)
        cmd.commit()
    }
}
