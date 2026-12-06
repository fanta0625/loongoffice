package org.loongoffice.validation;

import org.ofdrw.converter.ImageMaker;
import org.ofdrw.converter.utils.CommonUtil;
import org.ofdrw.core.basicStructure.pageObj.Content;
import org.ofdrw.core.basicStructure.pageObj.Page;
import org.ofdrw.core.basicStructure.pageObj.layer.CT_Layer;
import org.ofdrw.core.basicStructure.pageObj.layer.PageBlockType;
import org.ofdrw.core.basicStructure.pageObj.layer.block.CompositeObject;
import org.ofdrw.core.basicStructure.pageObj.layer.block.ImageObject;
import org.ofdrw.core.basicStructure.pageObj.layer.block.PathObject;
import org.ofdrw.core.basicStructure.pageObj.layer.block.TextObject;
import org.ofdrw.core.basicType.ST_Box;
import org.ofdrw.core.text.TextCode;
import org.ofdrw.reader.OFDReader;
import org.ofdrw.reader.PageInfo;

import javax.imageio.ImageIO;
import java.awt.image.BufferedImage;
import java.io.File;
import java.nio.file.Path;
import java.nio.file.Paths;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;

/**
 * Independent OFD reader used to verify the packages LoongOffice writes.
 *
 * <pre>
 *   inspect &lt;file.ofd&gt;            page count, page boxes and object counts
 *   text    &lt;file.ofd&gt; &lt;page&gt;     text of one page, in object order
 *   render  &lt;file.ofd&gt; &lt;page&gt; &lt;dpi&gt; &lt;out.png&gt;
 * </pre>
 */
public final class OfdCheck {
    public static void main(String[] args) throws Exception {
        if (args.length < 2) {
            System.err.println("usage: inspect <ofd> | text <ofd> <page> | render <ofd> <page> <dpi> <out.png>");
            System.exit(2);
        }
        Path path = Paths.get(args[1]);
        try (OFDReader reader = new OFDReader(path)) {
            switch (args[0]) {
                case "inspect":
                    inspect(reader);
                    break;
                case "text":
                    text(reader, Integer.parseInt(args[2]));
                    break;
                case "render":
                    render(reader, Integer.parseInt(args[2]), Integer.parseInt(args[3]), args[4]);
                    break;
                default:
                    System.err.println("unknown mode " + args[0]);
                    System.exit(2);
            }
        }
    }

    private static void inspect(OFDReader reader) throws Exception {
        List<PageInfo> pages = reader.getPageList();
        System.out.println("pages " + pages.size());
        for (int i = 0; i < pages.size(); ++i) {
            PageInfo info = pages.get(i);
            ST_Box size = info.getSize();
            Map<String, Integer> counts = new LinkedHashMap<>();
            Page page = info.getObj();
            walk(page, counts);
            System.out.printf("page %d %.3f x %.3f mm %s%n", i + 1, size.getWidth(), size.getHeight(),
                    counts);
        }
    }

    private static void walk(Page page, Map<String, Integer> counts) {
        Content content = page.getContent();
        if (content == null) {
            return;
        }
        List<CT_Layer> layers = content.getLayers();
        if (layers == null) {
            return;
        }
        for (CT_Layer layer : layers) {
            walkBlocks(layer.getPageBlocks(), counts);
        }
    }

    private static void walkBlocks(List<PageBlockType> blocks, Map<String, Integer> counts) {
        if (blocks == null) {
            return;
        }
        for (PageBlockType block : blocks) {
            String kind = block.getClass().getSimpleName();
            counts.merge(kind, 1, Integer::sum);
            if (block instanceof CompositeObject) {
                // A composite object refers to a resource that holds its own
                // content; only its own type is counted here.
                continue;
            }
        }
    }

    private static void text(OFDReader reader, int index) throws Exception {
        Page page = reader.getPageList().get(index).getObj();
        Content content = page.getContent();
        if (content == null || content.getLayers() == null) {
            return;
        }
        for (CT_Layer layer : content.getLayers()) {
            printText(layer.getPageBlocks(), "");
        }
    }

    private static void printText(List<PageBlockType> blocks, String indent) {
        if (blocks == null) {
            return;
        }
        for (PageBlockType block : blocks) {
            if (block instanceof TextObject) {
                TextObject text = (TextObject) block;
                StringBuilder sb = new StringBuilder();
                for (TextCode code : text.getTextCodes()) {
                    sb.append(code.getContent());
                }
                System.out.println(indent + text.getID() + "\t" + sb);
            }
        }
    }

    private static void render(OFDReader reader, int index, int dpi, String output) throws Exception {
        List<PageInfo> pages = reader.getPageList();
        double ppm = CommonUtil.dpiToPpm(dpi);
        ImageMaker maker = new ImageMaker(reader, ppm);
        BufferedImage image = maker.makePage(index);
        if (image == null) {
            throw new IllegalStateException("page " + index + " could not be rendered");
        }
        ImageIO.write(image, "png", new File(output));
        System.out.println("rendered page " + (index + 1) + " of " + pages.size() + " at " + dpi
                + " dpi -> " + output);
    }
}
