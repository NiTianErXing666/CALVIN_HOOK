package com.io.hook;

import android.util.Log;

import java.lang.reflect.Method;
import java.util.ArrayList;
import java.util.List;
import java.util.Set;

/**
 * Self-test for the Java method hook. Every case hooks, checks the behaviour
 * through the hook, unhooks and checks that the original behaviour is back.
 */
final class JavaHookTest {

    private JavaHookTest() {}

    // --- Targets -----------------------------------------------------------------

    static class Box {
        final int tag;

        Box(int tag) {
            this.tag = tag;
        }
    }

    public static int computeValue(int a, int b) {
        return a + b;
    }

    public static int computeValue(int a) {
        return a + 1;
    }

    public static String greet(String name) {
        return "hello " + name;
    }

    public static int thrower() {
        throw new IllegalStateException("original");
    }

    public int instanceValue(int x) {
        return x * 2;
    }

    // --- Harness -----------------------------------------------------------------

    private static final class Report {
        int total;
        int passed;
        final StringBuilder text = new StringBuilder();

        void check(String name, boolean ok, String detail) {
            total++;
            if (ok) passed++;
            text.append(ok ? "PASS  " : "FAIL  ").append(name);
            if (!detail.isEmpty()) text.append("  [").append(detail).append(']');
            text.append('\n');
            Log.i("HookDemo", (ok ? "PASS " : "FAIL ") + name + " " + detail);
        }

        void info(String line) {
            text.append("INFO  ").append(line).append('\n');
        }
    }

    private interface Case {
        void run(Report report) throws Throwable;
    }

    private static void run(Report report, String name, Case testCase) {
        try {
            testCase.run(report);
        } catch (Throwable t) {
            report.check(name, false, t.getClass().getSimpleName() + ": " + t.getMessage());
        }
    }

    static String run() {
        Report report = new Report();
        run(report, "static method: before rewrites args, after rewrites result", JavaHookTest::caseBeforeAfter);
        run(report, "invokeOriginalMethod bypasses the hook", JavaHookTest::caseInvokeOriginal);
        run(report, "MethodReplacement.returnConstant", JavaHookTest::caseReturnConstant);
        run(report, "MethodReplacement.DO_NOTHING", JavaHookTest::caseDoNothing);
        run(report, "instance method sees thisObject", JavaHookTest::caseInstance);
        run(report, "hookAllMethods covers both overloads", JavaHookTest::caseHookAllMethods);
        run(report, "hookAllConstructors", JavaHookTest::caseConstructors);
        run(report, "callbacks run in priority order", JavaHookTest::casePriorities);
        run(report, "unhooking one callback keeps the others", JavaHookTest::casePartialUnhook);
        run(report, "exception from the original reaches after and caller", JavaHookTest::caseOriginalThrows);
        run(report, "setThrowable replaces the result", JavaHookTest::caseSetThrowable);
        run(report, "throwing before callback is skipped", JavaHookTest::caseCallbackThrows);
        run(report, "hook / unhook 200 times", JavaHookTest::caseRepeated);
        run(report, "framework method (java.lang.Character)", JavaHookTest::caseFramework);
        report.text.append("\nJava hook: ").append(report.passed).append('/').append(report.total).append(" passed");
        return report.text.toString();
    }

    // --- Cases -------------------------------------------------------------------

    private static Method method(Class<?> clazz, String name, Class<?>... params) throws Throwable {
        return clazz.getDeclaredMethod(name, params);
    }

    private static void caseBeforeAfter(Report report) throws Throwable {
        Method target = method(JavaHookTest.class, "computeValue", int.class, int.class);
        boolean[] sawThis = {true};
        MethodHook.Unhook unhook = HookBridge.hookMethod(target, new MethodHook() {
            @Override
            protected void before(HookParam param) {
                sawThis[0] = param.thisObject != null;
                param.args[0] = 100;
                param.args[1] = 200;
            }

            @Override
            protected void after(HookParam param) {
                param.setResult((int) param.getResult() * 5);
            }
        });
        final int hooked = computeValue(1, 2);
        final boolean flagged = HookBridge.isHooked(target);
        unhook.unhook();
        final int restored = computeValue(1, 2);

        report.check("static method: before rewrites args, after rewrites result",
                hooked == 1500 && restored == 3 && flagged && !HookBridge.isHooked(target) && !sawThis[0],
                "hooked=" + hooked + " restored=" + restored);
    }

    private static void caseInvokeOriginal(Report report) throws Throwable {
        Method target = method(JavaHookTest.class, "computeValue", int.class, int.class);
        MethodHook.Unhook unhook = HookBridge.hookMethod(target, MethodReplacement.returnConstant(-1));
        Object direct = HookBridge.invokeOriginalMethod(target, null, new Object[]{10, 20});
        Object plain = HookBridge.invokeOriginalMethod(
                method(JavaHookTest.class, "computeValue", int.class), null, new Object[]{10});
        unhook.unhook();
        report.check("invokeOriginalMethod bypasses the hook",
                Integer.valueOf(30).equals(direct) && Integer.valueOf(11).equals(plain),
                "hooked target=" + direct + " unhooked target=" + plain);
    }

    private static void caseReturnConstant(Report report) throws Throwable {
        Method target = method(JavaHookTest.class, "computeValue", int.class, int.class);
        boolean[] originalRan = {false};
        MethodHook.Unhook unhook = HookBridge.hookMethod(target, new MethodReplacement() {
            @Override
            protected Object replace(HookParam param) {
                originalRan[0] = true;
                return 9999;
            }
        });
        final int hooked = computeValue(1, 2);
        unhook.unhook();
        report.check("MethodReplacement.returnConstant", hooked == 9999 && originalRan[0] && computeValue(1, 2) == 3,
                "hooked=" + hooked);
    }

    private static void caseDoNothing(Report report) throws Throwable {
        Method target = method(JavaHookTest.class, "greet", String.class);
        MethodHook.Unhook unhook = HookBridge.hookMethod(target, MethodReplacement.DO_NOTHING);
        final String hooked = greet("x");
        unhook.unhook();
        report.check("MethodReplacement.DO_NOTHING", hooked == null && "hello x".equals(greet("x")),
                "hooked=" + hooked);
    }

    private static void caseInstance(Report report) throws Throwable {
        final JavaHookTest receiver = new JavaHookTest();
        Method target = method(JavaHookTest.class, "instanceValue", int.class);
        Object[] seenThis = {null};
        MethodHook.Unhook unhook = HookBridge.hookMethod(target, new MethodHook() {
            @Override
            protected void after(HookParam param) {
                seenThis[0] = param.thisObject;
                param.setResult((int) param.getResult() * 10);
            }
        });
        final int hooked = receiver.instanceValue(21);
        unhook.unhook();
        final int restored = receiver.instanceValue(21);
        report.check("instance method sees thisObject",
                hooked == 420 && restored == 42 && seenThis[0] == receiver,
                "hooked=" + hooked + " restored=" + restored);
    }

    private static void caseHookAllMethods(Report report) throws Throwable {
        Set<MethodHook.Unhook> unhooks = HookBridge.hookAllMethods(JavaHookTest.class, "computeValue",
                MethodReplacement.returnConstant(777));
        final int twoArgs = computeValue(1, 2);
        final int oneArg = computeValue(1);
        for (MethodHook.Unhook unhook : unhooks) unhook.unhook();
        report.check("hookAllMethods covers both overloads",
                unhooks.size() == 2 && twoArgs == 777 && oneArg == 777 && computeValue(1, 2) == 3,
                "hooks=" + unhooks.size() + " (int,int)=" + twoArgs + " (int)=" + oneArg);
    }

    private static void caseConstructors(Report report) throws Throwable {
        boolean[] afterWithThis = {false};
        Set<MethodHook.Unhook> unhooks = HookBridge.hookAllConstructors(Box.class, new MethodHook() {
            @Override
            protected void before(HookParam param) {
                param.args[0] = 42;
            }

            @Override
            protected void after(HookParam param) {
                afterWithThis[0] = param.thisObject instanceof Box;
            }
        });
        final Box box = new Box(5);
        for (MethodHook.Unhook unhook : unhooks) unhook.unhook();
        final Box restored = new Box(5);
        report.check("hookAllConstructors",
                unhooks.size() == 1 && box.tag == 42 && restored.tag == 5 && afterWithThis[0],
                "hooked tag=" + box.tag + " restored tag=" + restored.tag);
    }

    private static void casePriorities(Report report) throws Throwable {
        Method target = method(JavaHookTest.class, "computeValue", int.class, int.class);
        List<String> order = new ArrayList<>();
        MethodHook.Unhook high = HookBridge.hookMethod(target, new MethodHook(MethodHook.PRIORITY_HIGHEST) {
            @Override
            protected void before(HookParam param) {
                order.add("high-before");
            }

            @Override
            protected void after(HookParam param) {
                order.add("high-after");
                param.setResult((int) param.getResult() + 1);
            }
        });
        MethodHook.Unhook low = HookBridge.hookMethod(target, new MethodHook(MethodHook.PRIORITY_LOWEST) {
            @Override
            protected void before(HookParam param) {
                order.add("low-before");
            }

            @Override
            protected void after(HookParam param) {
                order.add("low-after");
            }
        });
        final int hooked = computeValue(1, 2);
        high.unhook();
        low.unhook();
        report.check("callbacks run in priority order",
                order.equals(List.of("high-before", "low-before", "low-after", "high-after")) && hooked == 4,
                "order=" + order + " result=" + hooked);
    }

    private static void casePartialUnhook(Report report) throws Throwable {
        Method target = method(JavaHookTest.class, "computeValue", int.class, int.class);
        MethodHook.Unhook first = HookBridge.hookMethod(target, MethodReplacement.returnConstant(111));
        MethodHook.Unhook second = HookBridge.hookMethod(target, MethodReplacement.returnConstant(222));
        final int both = computeValue(1, 2);  // same priority: either may win, but it is a hook result
        first.unhook();
        final int one = computeValue(1, 2);
        second.unhook();
        final int restored = computeValue(1, 2);
        report.check("unhooking one callback keeps the others",
                (both == 111 || both == 222) && one == 222 && restored == 3 && !HookBridge.isHooked(target),
                "both=" + both + " one=" + one + " restored=" + restored);
    }

    private static void caseOriginalThrows(Report report) throws Throwable {
        Method target = method(JavaHookTest.class, "thrower");
        Throwable[] seen = {null};
        MethodHook.Unhook unhook = HookBridge.hookMethod(target, new MethodHook() {
            @Override
            protected void after(HookParam param) {
                seen[0] = param.getThrowable();
            }
        });
        String thrown = "none";
        try {
            thrower();
        } catch (Throwable t) {
            thrown = t.getMessage();
        }
        unhook.unhook();
        report.check("exception from the original reaches after and caller",
                seen[0] instanceof IllegalStateException && "original".equals(thrown),
                "seen=" + seen[0] + " thrown=" + thrown);
    }

    private static void caseSetThrowable(Report report) throws Throwable {
        Method target = method(JavaHookTest.class, "computeValue", int.class, int.class);
        boolean[] originalRan = {true};
        MethodHook.Unhook unhook = HookBridge.hookMethod(target, new MethodHook() {
            @Override
            protected void before(HookParam param) {
                originalRan[0] = false;
                param.setThrowable(new UnsupportedOperationException("blocked"));
            }
        });
        String thrown = "none";
        try {
            computeValue(1, 2);
        } catch (Throwable t) {
            thrown = t.getMessage();
        }
        unhook.unhook();
        report.check("setThrowable replaces the result",
                "blocked".equals(thrown) && !originalRan[0] && computeValue(1, 2) == 3,
                "thrown=" + thrown);
    }

    private static void caseCallbackThrows(Report report) throws Throwable {
        Method target = method(JavaHookTest.class, "computeValue", int.class, int.class);
        MethodHook.Unhook unhook = HookBridge.hookMethod(target, new MethodHook() {
            @Override
            protected void before(HookParam param) {
                throw new RuntimeException("callback bug");
            }
        });
        final int hooked = computeValue(1, 2);
        unhook.unhook();
        report.check("throwing before callback is skipped", hooked == 3, "result=" + hooked);
    }

    private static void caseRepeated(Report report) throws Throwable {
        Method target = method(JavaHookTest.class, "computeValue", int.class, int.class);
        int wrong = 0;
        for (int i = 0; i < 200; i++) {
            MethodHook.Unhook unhook = HookBridge.hookMethod(target, MethodReplacement.returnConstant(i));
            if (computeValue(1, 2) != i) wrong++;
            unhook.unhook();
            if (computeValue(1, 2) != 3) wrong++;
        }
        report.check("hook / unhook 200 times", wrong == 0, "wrong results=" + wrong);
    }

    private static void caseFramework(Report report) throws Throwable {
        // A boot classpath method: compiled code lives in the boot image, not in this app.
        Method target = method(Character.class, "toUpperCase", char.class);
        MethodHook.Unhook unhook = HookBridge.hookMethod(target, new MethodHook() {
            @Override
            protected void after(HookParam param) {
                param.setResult('Z');
            }
        });
        final char hooked = Character.toUpperCase('a');
        unhook.unhook();
        final char restored = Character.toUpperCase('a');
        report.check("framework method (java.lang.Character)",
                hooked == 'Z' && restored == 'A', "hooked=" + hooked + " restored=" + restored);
    }
}
