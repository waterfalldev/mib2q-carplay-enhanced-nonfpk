import com.luka.carplay.bus.CarplayBus;
import com.luka.carplay.cluster.ClusterVideo;
import com.luka.carplay.cluster.MostMapConfig;
import com.luka.carplay.cluster.MostPresentation;
import de.audi.tghu.fwhmi.DisplayManagerMIB2High;
import java.io.DataInputStream;
import java.io.File;
import java.lang.reflect.Method;
import java.net.Socket;
import java.util.HashMap;
import java.util.List;
import java.util.Map;
import static testsupport.TestSupport.*;

/** The MOST MAP view through MostPresentation's shared engine, against the shipping display
 *  manager and stock core: MAP 72 -> 82 = {99} only for a measured, renderer-confirmed
 *  window, released back to stock, independent of the arrows view; requested by CarPlay
 *  guidance or the phone owning navigation, only while the phone's cluster stream is live;
 *  the wheel zooms it only then. */
public final class MostMapViewTest {

    /** The engine's MAP request itself, below the guidance-and-stream rule. */
    static void requestMap(boolean on) throws Exception {
        Method m = MostPresentation.class.getDeclaredMethod("setMapRequested", boolean.class);
        m.setAccessible(true);
        m.invoke(null, Boolean.valueOf(on));
    }

    static final class Rig implements AutoCloseable {
        final MostArrowsTest.Hmi hmi = new MostArrowsTest.Hmi();
        final MostArrowsTest.Dsi dsi = new MostArrowsTest.Dsi();
        final Map<Integer, int[]> extents = new HashMap<Integer, int[]>();
        final DisplayManagerMIB2High dm = MostArrowsTest.displayManager(dsi, hmi, extents);
        final MostArrowsTest.Listener listener = new MostArrowsTest.Listener();
        final File request, ready;

        Rig() throws Exception {
            // Existing navigation/stream cases explicitly exercise the route-only policy.
            setStatic(com.luka.carplay.connectivity.CarPlaySettingsUi.class,"currentAltScreen",
                Integer.valueOf(com.luka.carplay.connectivity.CarPlaySettingsUi.ALTSCREEN_WHEN_NAVIGATING));
            listener.hmi = hmi;
            MostArrowsTest.mostSession(true);
            Method defineContexts = DisplayManagerMIB2High.class.getDeclaredMethod("defineContexts");
            defineContexts.setAccessible(true);
            defineContexts.invoke(dm);
            MostArrowsTest.freshOutputRequest();
            request = new File((String) MostArrowsTest.viewField("MAP", "outputRequestPath"));
            ready = new File((String) MostArrowsTest.viewField("MAP", "outputReadyPath"));
        }

        void choose(int ctx) throws Exception { MostArrowsTest.stockSwitch(hmi, dm, ctx, 1, listener); }

        /** The display service's late answer, filled in as stock's DSI listener does. */
        void measured(final int w, final int h) throws Exception {
            hmi.run(new Runnable() { public void run() { extents.put(Integer.valueOf(33), new int[]{w, h}); } });
        }

        String requestText() throws Exception { return MostArrowsTest.read(request); }

        void report(String line) throws Exception { MostArrowsTest.write(ready, line); }

        boolean waitForRequest(String line, long ms) throws Exception {
            long end = System.currentTimeMillis() + ms;
            while (System.currentTimeMillis() < end) {
                if (line.equals(requestText())) return true;
                Thread.sleep(20);
            }
            return false;
        }

        public void close() throws Exception {
            MostPresentation.setMapLive(false);
            MostPresentation.setActive(false);
            MostPresentation.setNavigationOwner(0);
            hmi.idle();
            Thread.sleep(50);
            hmi.idle();
            check(dsi.offHmi.isEmpty(), "Every display-service call runs on the HMI thread: " + dsi.offHmi);
            MostArrowsTest.endSession();
            hmi.thread.interrupt();
        }
    }

    /* map02: stock reports -1x-1 until its map is ready.  An unknown source keeps being asked
     * for, never guessed: no request, no composition until a real size; then 82 only once the
     * renderer confirms exactly that window, however long that takes (the arrows compose once
     * for diagnosis). */
    private static void measuredConfirmedWindowOnly() throws Exception {
        try (Rig r = new Rig()) {
            r.extents.put(Integer.valueOf(33), new int[]{-1, -1});
            r.choose(72);
            r.dsi.drain();
            requestMap(true);
            Thread.sleep(1600);                          /* one fresh read during startup */
            r.hmi.idle();
            List<String> calls = r.dsi.drain();
            check(MostArrowsTest.count(calls, "getExtents 33") >= 2, "An unknown MAP source is re-queried: " + calls);
            check(r.requestText() == null && !MostArrowsTest.hasPrefix(calls, "switch ")
                && !MostArrowsTest.hasPrefix(calls, "crop "), "Unknown extents: no window request, no composition");
            r.measured(800, 298);
            check(r.waitForRequest("0800 0298\n", 2000L), "The measured size is requested: " + r.requestText());
            Object oldRetry = MostArrowsTest.viewField("MAP", "readyWaitSerial");
            Thread.sleep(MostPresentation.READY_WAIT_MS + 1000L);
            r.hmi.idle();
            check(!MostArrowsTest.hasPrefix(r.dsi.drain(), "switch 82") && !MostPresentation.isMapActive(),
                "An unconfirmed window is never composed");
            r.listener.seen.clear();
            r.report("0800 0298 0000001234.0000000001\n");
            check(MostArrowsTest.waitFor(r.dsi, "switch 82 term 4", 2000L), "The confirmed window is composed as 82");
            r.hmi.idle();
            check(MostPresentation.isMapActive() && MostPresentation.substitute(1, 72) == 82,
                "Stock's MAP 72 now composes 82");
            Thread.sleep(50);
            r.hmi.idle();
            check(r.listener.seen.contains("72 term 1") && !r.listener.seen.contains("82 term 1")
                && !r.listener.seen.contains("3 term 1"), "Stock's listener sees its logical MAP 72: " + r.listener.seen);

            /* Release: stock 72 back before 99 is hidden, and the window request withdrawn. */
            r.dsi.drain();
            requestMap(false);
            r.hmi.idle();
            List<String> off = r.dsi.drain();
            check(off.contains("switch 72 term 4") && off.contains("opacity 99=0")
                && off.indexOf("switch 72 term 4") < off.lastIndexOf("opacity 99=0"),
                "Release restores stock MAP before hiding 99: " + off);
            check(!MostPresentation.isMapActive() && r.requestText() == null,
                "Release withdraws the renderer's map window request");
            Object map = MostArrowsTest.view("MAP");
            Method retry = MostPresentation.class.getDeclaredMethod("writeOutput", map.getClass(),
                int.class, int.class, String.class, int.class);
            retry.setAccessible(true);
            retry.invoke(null, map, 800, 298, "0800 0298\n", oldRetry);
            check(r.requestText() == null, "A retired retry cannot recreate the withdrawn MAP request");
        }
    }

    /* The first composition writes the placement; a new window token re-composes. */
    private static void placementAndWindowToken() throws Exception {
        try (Rig r = new Rig()) {
            r.extents.put(Integer.valueOf(33), new int[]{800, 298});
            r.choose(72);
            r.report("0800 0298 0000001234.0000000001\n");
            r.dsi.drain();
            requestMap(true);
            check(MostArrowsTest.waitFor(r.dsi, "switch 82 term 4", 3000L), "Composed over window token 1");
            r.hmi.idle();
            List<String> calls = r.dsi.drain();
            check(calls.contains("crop 99 src(0,0 800x298) dst(0,0 800x298)") && calls.contains("opacity 99=100"),
                "99 is placed at the measured size and made visible: " + calls);
            check(MostPresentation.describe().indexOf("mapPlacement={window 800x298 from stock MAP}") >= 0,
                "The placement is described: " + MostPresentation.describe());
            // Both requests reach the HMI before either can be dispatched.
            r.hmi.run(() -> {
                try { requestMap(false); requestMap(true); }
                catch (Exception e) { throw new AssertionError(e); }
            });
            r.hmi.idle();
            check(!MostArrowsTest.hasPrefix(r.dsi.drain(), "switch "), "Off/on kept the existing window");
            Object oldWindow = MostArrowsTest.viewField("MAP", "composeSerial");
            r.report("0800 0298 0000001234.0000000002\n");
            check(MostArrowsTest.waitFor(r.dsi, "switch 82 term 4", 3000L), "A new window is composed again");
            r.hmi.idle();
            check(MostPresentation.isMapActive(), "Still composed after the new window");
            r.dsi.drain();
            Object map = MostArrowsTest.view("MAP");
            Object owner = field(MostPresentation.class, "owner").get(null);
            Method reset = MostPresentation.class.getDeclaredMethod("postHandBack", map.getClass(),
                MostPresentation.ContextOwner.class, int.class, String.class);
            reset.setAccessible(true);
            reset.invoke(null, map, owner, oldWindow, "old window");
            r.hmi.idle();
            check(!MostArrowsTest.hasPrefix(r.dsi.drain(), "switch ") && MostPresentation.isMapActive(),
                "An old watcher cannot reset the new window");
        }
    }

    private static void delayedArrowsSize() throws Exception {
        try (Rig r = new Rig()) {
            r.choose(73);
            MostPresentation.setActive(true);
            check(MostArrowsTest.waitFor(r.dsi, "switch 83 term 4", 2000L), "Arrows start at fallback size");
            r.hmi.run(() -> {
                r.extents.put(20, new int[]{400, 220});
                // Keep all queued checks behind this event until the three-second poll ends.
                try { Thread.sleep(3300); }
                catch (InterruptedException e) { throw new AssertionError(e); }
            });
            check(MostArrowsTest.waitFor(r.dsi, "crop 98 src(0,0 400x220) dst(0,0 400x220)", 2000L),
                "Delayed HMI still applies the measured arrows size");
        }
    }

    /* Arrows and MAP are two views of one engine: each substitutes only its own context.
     * Guidance requests the arrows, and the MAP view only while the cluster stream is live. */
    private static void viewsAreIndependent() throws Exception {
        try (Rig r = new Rig()) {
            r.extents.put(Integer.valueOf(33), new int[]{800, 298});
            r.report("0800 0298 0000001234.0000000001\n");
            MostPresentation.setActive(true);            /* arrows: the scratch renderer is instant */
            long end = System.currentTimeMillis() + 3000L;
            while (!MostPresentation.isActive() && System.currentTimeMillis() < end) Thread.sleep(20);
            Thread.sleep(300);
            r.hmi.idle();
            check(MostPresentation.isActive() && !MostPresentation.isMapActive(),
                "Guidance without a live cluster stream takes the arrows view only");
            MostPresentation.setMapLive(true);
            end = System.currentTimeMillis() + 3000L;
            while ((!MostPresentation.isActive() || !MostPresentation.isMapActive()) && System.currentTimeMillis() < end)
                Thread.sleep(20);
            check(MostPresentation.isActive() && MostPresentation.isMapActive(), "Both views composed");
            /* The map rate takes precedence over arrows while both are composed. */
            final DisplayManagerMIB2High dmRef = r.dm;
            r.hmi.run(new Runnable() { public void run() { dmRef.setUpdateRate(1, 10); } });
            List<String> rate = r.dsi.drain();
            check(rate.contains("setUpdateRate 4 " + MostMapConfig.FPS), "Configured MOST map rate: " + rate);
            check(MostPresentation.substituteRate(1, 1) == 1 && MostPresentation.substituteRate(1, 0) == 0,
                "Map composition preserves low-power and stopped streams");
            r.dsi.drain();
            r.choose(73);
            r.choose(72);
            r.choose(76);
            List<String> calls = r.dsi.drain();
            check(calls.indexOf("switch 83 term 4") >= 0 && calls.indexOf("switch 82 term 4") > calls.indexOf("switch 83 term 4")
                && calls.contains("switch 76 term 4"), "73 -> 83, 72 -> 82, alternate map 76 stays stock: " + calls);
            check(MostPresentation.logicalContext(83) == 73 && MostPresentation.logicalContext(82) == 72
                && MostPresentation.logicalContext(76) == 76, "Composed contexts map back to their stock views");
            r.choose(82);
            check(((Integer) field(DisplayManagerMIB2High.class, "lastClusterRequest").get(r.dm)).intValue() == 72,
                "A re-issued 82 is remembered as stock MAP 72");
            r.dsi.drain();
            MostPresentation.setMapLive(false);
            r.hmi.idle();
            check(MostPresentation.isActive() && !MostPresentation.isMapActive(),
                "The stream ending releases the MAP view and keeps the arrows");
            rate = r.dsi.drain();
            check(rate.contains("setUpdateRate 4 30"), "The arrows alone stream at 30 again: " + rate);
            MostPresentation.setMapLive(true);
            end = System.currentTimeMillis() + 3000L;
            while (!MostPresentation.isMapActive() && System.currentTimeMillis() < end) Thread.sleep(20);
            check(MostPresentation.isMapActive(), "A live stream again during guidance: the MAP view again");
            MostPresentation.setActive(false);
            r.hmi.idle();
            check(!MostPresentation.isActive() && !MostPresentation.isMapActive(), "Guidance ending releases both views");
        }
    }

    /* A phone app navigating without route guidance (Waze): the phone owning CarPlay's
     * navigation app state takes the MAP view while the stream is live, never the arrows. */
    private static void phoneNavigationWithoutGuidance() throws Exception {
        try (Rig r = new Rig()) {
            r.extents.put(Integer.valueOf(33), new int[]{800, 298});
            r.report("0800 0298 0000001234.0000000001\n");
            MostPresentation.setMapLive(true);
            r.hmi.idle();
            check(!MostPresentation.isMapActive(), "A live stream without navigation: the Audi map stays");
            MostPresentation.setNavigationOwner(1);
            r.hmi.idle();
            check(!MostPresentation.isMapActive(), "The head unit owning navigation: the Audi map stays");
            MostPresentation.setNavigationOwner(2);
            long end = System.currentTimeMillis() + 3000L;
            while (!MostPresentation.isMapActive() && System.currentTimeMillis() < end) Thread.sleep(20);
            check(MostPresentation.isMapActive() && !MostPresentation.isActive(),
                "The phone owning navigation takes the MAP view and leaves the arrows");
            MostPresentation.setMapLive(false);
            r.hmi.idle();
            check(!MostPresentation.isMapActive(), "The stream ending releases it");
            MostPresentation.setMapLive(true);
            end = System.currentTimeMillis() + 3000L;
            while (!MostPresentation.isMapActive() && System.currentTimeMillis() < end) Thread.sleep(20);
            check(MostPresentation.isMapActive(), "A live stream again while the phone navigates: the MAP view again");
            MostPresentation.setNavigationOwner(3);
            r.hmi.idle();
            check(!MostPresentation.isMapActive(), "The phone giving navigation up releases it");
        }
    }

    /** The next CMD_MOST_MAP_ZOOM the hook reads (past others, such as the sync request): its one
     *  signed step byte, or -128 when malformed. */
    private static int zoomFrame(DataInputStream in) throws Exception { return frame(in, CarplayBus.CMD_MOST_MAP_ZOOM); }

    private static int frame(DataInputStream in, int wanted) throws Exception {
        return frame(in, wanted, false, -1);
    }

    private static int frame(DataInputStream in, int wanted, boolean selected, int colour) throws Exception {
        while (true) {
            if (in.readInt() != CarplayBus.MAGIC) return -128;
            in.readInt();
            int type = in.readUnsignedShort(), flags = in.readUnsignedByte();
            in.readByte();
            int len = in.readInt();
            byte[] body = new byte[len];
            in.readFully(body);
            if (type != wanted) continue;
            if (flags != CarplayBus.FLAG_BINARY || len != (colour >= 0 ? 3 : 1)) return -128;
            if (colour >= 0 && (body[1] != (selected ? 1 : 0) || body[2] != colour)) return -128;
            return body[0];
        }
    }

    /* The steering-wheel roller zooms the phone's map only while the MAP view shows it (its
     * stream live and composed): one bus frame per report, capped; otherwise stock's map. */
    private static void wheelZoom() throws Exception {
        ClusterVideo video = ClusterVideo.getInstance();
        Socket hook = null;
        try (Rig r = new Rig()) {
            r.extents.put(Integer.valueOf(33), new int[]{800, 298});
            r.report("0800 0298 0000001234.0000000001\n");
            check(!video.zoom(1), "No cluster stream: the wheel is stock's");
            video.start();
            long end = System.currentTimeMillis() + 3000L;
            while (hook == null && System.currentTimeMillis() < end) {
                try { hook = new Socket("127.0.0.1", CarplayBus.PORT); } catch (java.io.IOException e) { Thread.sleep(20); }
            }
            while (!CarplayBus.getInstance().isConnected() && System.currentTimeMillis() < end) Thread.sleep(20);
            check(hook != null && CarplayBus.getInstance().isConnected(), "The fake hook is connected");
            hook.setSoTimeout(3000);
            DataInputStream in = new DataInputStream(hook.getInputStream());
            byte[] live = "live:b:true\nstream:n:1\n".getBytes("UTF-8");
            video.onFrame(CarplayBus.EVT_MOST_MAP_VIDEO, 0, live, live.length);
            check(!MostPresentation.isMapActive() && !video.zoom(1), "A live stream outside guidance: still stock's");
            MostPresentation.setActive(true);
            end = System.currentTimeMillis() + 3000L;
            while (!MostPresentation.isMapActive() && System.currentTimeMillis() < end) Thread.sleep(20);
            check(MostPresentation.isMapActive(), "Guidance with the live stream composes the MAP view");
            check(!video.zoom(0), "No step: nothing to send");
            check(video.zoom(-2) && zoomFrame(in) == -2, "Two steps in reach the hook");
            check(video.zoom(100) && zoomFrame(in) == 8, "A burst is capped at 8 steps out");
            byte[] ended = "live:b:false\nstream:n:1\n".getBytes("UTF-8");
            video.onFrame(CarplayBus.EVT_MOST_MAP_VIDEO, 0, ended, ended.length);
            check(!video.zoom(1), "The stream ended: stock's again");
        } finally {
            video.stop();
            CarplayBus.getInstance().stop();
            if (hook != null) hook.close();
        }
    }

    /* The cluster map theme: the cluster's Light and Dark settings fix it, Automatic follows the MMI. */
    private static void clusterTheme() throws Exception {
        ClusterVideo video = ClusterVideo.getInstance();
        Socket hook = null;
        try {
            video.setClusterColour(ClusterVideo.COLOUR_DAY);
            video.start();
            long end = System.currentTimeMillis() + 3000L;
            while (hook == null && System.currentTimeMillis() < end) {
                try { hook = new Socket("127.0.0.1", CarplayBus.PORT); } catch (java.io.IOException e) { Thread.sleep(20); }
            }
            while (!CarplayBus.getInstance().isConnected() && System.currentTimeMillis() < end) Thread.sleep(20);
            check(hook != null && CarplayBus.getInstance().isConnected(), "The fake hook is connected");
            hook.setSoTimeout(3000);
            DataInputStream in = new DataInputStream(hook.getInputStream());
            int a = CarplayBus.CMD_MOST_MAP_APPEARANCE;
            video.setNightMode(true);
            check(frame(in, a, false, ClusterVideo.COLOUR_DAY) == 0, "Cluster set to Light: day even when the MMI is at night");
            video.setClusterColour(ClusterVideo.COLOUR_AUTO);
            check(frame(in, a, true, ClusterVideo.COLOUR_AUTO) == 1, "Automatic follows the MMI's night");
            video.setNightMode(false);
            check(frame(in, a, false, ClusterVideo.COLOUR_AUTO) == 0, "Automatic follows the MMI back to day");
            video.setClusterColour(ClusterVideo.COLOUR_DAY);
            check(frame(in, a, true, ClusterVideo.COLOUR_DAY) == 0, "Automatic day to Light is an explicit selection");
            video.setClusterColour(ClusterVideo.COLOUR_NIGHT);
            check(frame(in, a, true, ClusterVideo.COLOUR_NIGHT) == 1, "Changed to Dark while driving: night at once");
            byte[] live = "live:b:true\nstream:n:2\n".getBytes("UTF-8");
            video.onFrame(CarplayBus.EVT_MOST_MAP_VIDEO, 0, live, live.length);
            check(frame(in, a, false, ClusterVideo.COLOUR_NIGHT) == 1, "A new stream gets the cluster's setting");
        } finally {
            video.stop();
            video.setClusterColour(ClusterVideo.COLOUR_AUTO);
            CarplayBus.getInstance().stop();
            if (hook != null) hook.close();
        }
    }

    private static void mapSetting() throws Exception {
        try (Rig r=new Rig()) {
            r.extents.put(Integer.valueOf(33),new int[]{800,298});
            r.choose(72);
            r.report("0800 0298 0000001234.0000000001\n");
            com.luka.carplay.connectivity.CarPlaySettingsUi.selectAltScreen(0);
            MostPresentation.setNavigationOwner(2);
            com.luka.carplay.core.AltScreenModule.setNavActive(true);
            MostPresentation.setMapLive(true);
            Thread.sleep(200);
            r.hmi.idle();
            check(!MostPresentation.isMapActive() && r.requestText()==null,
                "Maps off must keep Audi MAP during phone guidance and a live stream");
            com.luka.carplay.connectivity.CarPlaySettingsUi.selectAltScreen(1);
            check(MostArrowsTest.waitFor(r.dsi,"switch 82 term 4",3000L),
                "Maps on must apply the current live MOST map without another phone event");
            long arrowsDeadline=System.currentTimeMillis()+3000L;
            while (!MostPresentation.isActive() && System.currentTimeMillis()<arrowsDeadline) Thread.sleep(20);
            r.hmi.idle();
            check(MostPresentation.isMapActive() && MostPresentation.isActive(),"both views active before maps toggle");
            r.dsi.drain();
            com.luka.carplay.connectivity.CarPlaySettingsUi.selectAltScreen(0);
            r.hmi.idle();
            List<String> off=r.dsi.drain();
            check(off.contains("switch 72 term 4") && off.contains("opacity 99=0")
                && off.indexOf("switch 72 term 4")<off.lastIndexOf("opacity 99=0"),
                "Maps off restores Audi MAP before hiding the phone window: "+off);
            check(!MostPresentation.isMapActive() && MostPresentation.isActive() && r.requestText()==null,
                "Maps off releases only the MAP view and keeps guidance arrows");
            MostPresentation.setMapLive(false);
            MostPresentation.setNavigationOwner(0);
            com.luka.carplay.core.AltScreenModule.setNavActive(false);
            MostPresentation.setMapLive(true);
            MostPresentation.setNavigationOwner(2);
            r.hmi.idle();
            check(!MostPresentation.isMapActive() && r.requestText()==null,
                "live/owner events cannot undo maps off, including navigation without RGI");
            com.luka.carplay.connectivity.CarPlaySettingsUi.selectAltScreen(1);
            check(MostArrowsTest.waitFor(r.dsi,"switch 82 term 4",3000L),
                "Maps on also restores phone navigation without route-guidance messages");
            r.hmi.idle();
            check(MostPresentation.isMapActive() && !MostPresentation.isActive(),
                "map setting does not invent guidance arrows");
        } finally {
            setStatic(com.luka.carplay.connectivity.CarPlaySettingsUi.class,"currentAltScreen",Integer.valueOf(1));
        }
    }

    private static void alwaysOnPolicy() throws Exception {
        try (Rig r=new Rig()) {
            r.extents.put(Integer.valueOf(33),new int[]{800,298});
            r.choose(72);
            r.report("0800 0298 0000001234.0000000001\n");
            MostPresentation.setMapLive(true);
            r.hmi.idle();
            check(!MostPresentation.isMapActive() && r.requestText()==null,"When navigating stays stock while idle");
            com.luka.carplay.connectivity.CarPlaySettingsUi.selectAltScreen(
                com.luka.carplay.connectivity.CarPlaySettingsUi.ALTSCREEN_ON);
            check(MostArrowsTest.waitFor(r.dsi,"switch 82 term 4",3000L),"legacy On/Always on shows the live map without navigation");
            check(MostPresentation.isMapActive() && !MostPresentation.isActive(),"Always on does not invent guidance arrows");
            MostPresentation.setNavigationOwner(2);
            com.luka.carplay.core.AltScreenModule.setNavActive(true);
            com.luka.carplay.core.AltScreenModule.setNavActive(false);
            MostPresentation.setNavigationOwner(0);
            r.hmi.idle();
            check(MostPresentation.isMapActive(),"Always on keeps the map after navigation ends");
            MostPresentation.setMapLive(false);
            r.hmi.idle();
            check(!MostPresentation.isMapActive() && r.requestText()==null,"Always on still releases a missing stream");
            MostPresentation.setMapLive(true);
            check(MostArrowsTest.waitFor(r.dsi,"switch 82 term 4",3000L),"Always on resumes when the stream returns");
            com.luka.carplay.connectivity.CarPlaySettingsUi.selectAltScreen(
                com.luka.carplay.connectivity.CarPlaySettingsUi.ALTSCREEN_WHEN_NAVIGATING);
            r.hmi.idle();
            check(!MostPresentation.isMapActive() && r.requestText()==null,"switching to When navigating releases an idle map");
            MostPresentation.setNavigationOwner(2);
            check(MostArrowsTest.waitFor(r.dsi,"switch 82 term 4",3000L),"When navigating also follows phone navigation without RGI");
            MostPresentation.setNavigationOwner(0);
            r.hmi.idle();
            check(!MostPresentation.isMapActive(),"When navigating releases when phone navigation ends");
        } finally {
            setStatic(com.luka.carplay.connectivity.CarPlaySettingsUi.class,"currentAltScreen",Integer.valueOf(1));
        }
    }

    public static void main(String[] args) throws Exception {
        if (args.length>0 && args[0].equals("settings")) {
            mapSetting();
            alwaysOnPolicy();
            System.out.println("MostMapViewTest settings: PASS ("+checks+" checks)");
            return;
        }
        measuredConfirmedWindowOnly();
        placementAndWindowToken();
        delayedArrowsSize();
        viewsAreIndependent();
        phoneNavigationWithoutGuidance();
        mapSetting();
        alwaysOnPolicy();
        wheelZoom();
        clusterTheme();
        System.out.println("MostMapViewTest: measured, confirmed MAP window only, stock restoration, independent views, the navigation-and-stream rule, wheel zoom and the cluster theme PASS (" + checks + " checks)");
    }
}
