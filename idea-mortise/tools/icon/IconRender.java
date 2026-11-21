/* SPDX-License-Identifier: Apache-2.0 */
/*
 * 图标渲染探针：用 IDEA 自带的 jsvg 把 SVG 渲染成 PNG
 *
 * 参数：<svg 路径> <边长 px> <输出 png>
 * 渲染口径与 IDE 一致：读 SVG 的 viewBox，按视图框等比缩放到目标像素尺寸再绘制
 */

import com.github.weisj.jsvg.SVGDocument;
import com.github.weisj.jsvg.parser.SVGLoader;
import com.github.weisj.jsvg.view.ViewBox;

import javax.imageio.ImageIO;
import java.awt.Graphics2D;
import java.awt.RenderingHints;
import java.awt.image.BufferedImage;
import java.nio.file.Files;
import java.nio.file.Path;

public final class IconRender {

    private IconRender() {
    }

    public static void main(String[] args) throws Exception {
        if (args.length < 3) {
            System.err.println("用法：IconRender <svg> <边长> <输出 png>");
            System.exit(2);
        }
        Path svgPath = Path.of(args[0]);
        int size = Integer.parseInt(args[1]);
        Path out = Path.of(args[2]);

        SVGDocument document = new SVGLoader().load(svgPath.toUri().toURL());
        if (document == null) {
            throw new IllegalStateException("SVG 解析失败：" + svgPath);
        }
        BufferedImage image = new BufferedImage(size, size, BufferedImage.TYPE_INT_ARGB);
        Graphics2D graphics = image.createGraphics();
        graphics.setRenderingHint(RenderingHints.KEY_ANTIALIASING, RenderingHints.VALUE_ANTIALIAS_ON);
        graphics.setRenderingHint(RenderingHints.KEY_STROKE_CONTROL, RenderingHints.VALUE_STROKE_PURE);
        graphics.setRenderingHint(RenderingHints.KEY_RENDERING, RenderingHints.VALUE_RENDER_QUALITY);
        ViewBox viewBox = document.viewBox();
        double scale = Math.min(size / (double) viewBox.getWidth(), size / (double) viewBox.getHeight());
        graphics.scale(scale, scale);
        document.render(null, graphics, viewBox);
        graphics.dispose();

        Files.createDirectories(out.toAbsolutePath().getParent());
        ImageIO.write(image, "png", out.toFile());
    }
}
