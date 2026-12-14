import java.io.File
import org.jetbrains.intellij.platform.gradle.IntelliJPlatformType
import org.jetbrains.intellij.platform.gradle.tasks.PrepareSandboxTask

plugins {
    java
    id("org.jetbrains.intellij.platform") version "2.20.1"
}

group = "com.mortise"
version = providers.gradleProperty("pluginVersion").get()

/*
 * 平台来源：优先本地安装（离线可构建），其次按版本下载
 * 本地路径探测顺序：-PintellijPlatformPath → $MORTISE_IDEA_HOME → Toolbox 默认目录
 */
fun localPlatformPath(): String? {
    val explicit = sequenceOf(
        providers.gradleProperty("intellijPlatformPath").orNull,
        System.getenv("MORTISE_IDEA_HOME"),
        System.getProperty("mortise.idea.home"),
    ).filterNotNull().map(String::trim).firstOrNull { it.isNotEmpty() }
    if (explicit != null) return explicit
    val toolbox = File(System.getProperty("user.home"), ".local/share/JetBrains/Toolbox/apps/intellij-idea")
    return if (toolbox.isDirectory) toolbox.absolutePath else null
}

repositories {
    mavenCentral()
    intellijPlatform {
        defaultRepositories()
    }
}

dependencies {
    intellijPlatform {
        val local = localPlatformPath()
        if (local != null) {
            local(local)
        } else {
            create(
                IntelliJPlatformType.IntellijIdeaUltimate,
                providers.gradleProperty("intellijPlatformVersion").get(),
            )
        }
        bundledPlugin("com.intellij.mcpServer")
    }
    testImplementation("junit:junit:4.13.2")
    intellijPlatform {
        testFramework(org.jetbrains.intellij.platform.gradle.TestFrameworkType.Platform)
        /* 可选依赖：测试里显式加载 IDEA 自带 MCP 服务器插件，才能验证 EP 注册 */
        testBundledPlugin("com.intellij.mcpServer")
    }
}

/*
 * Java toolchain（修：让 `./gradlew` 在「系统只装了 JRE 25」的机器上也能构建）
 *
 * 工具链的实际「登记」在 settings.gradle.kts + `.gradle-toolchain.properties`（Gradle 只在
 * 启动早期读 `org.gradle.java.installations.paths`，脚本里设置太晚）。这里只负责：
 *   - 语言版本可用 `-PjavaToolchainVersion=<大版本>` 覆盖（默认 25）；
 *   - **字节码固定 release = 25**（插件 `since-build=262` 的要求；用更高版本的 javac
 *     交叉编译出 25 的 class 完全合法）
 */
val javaToolchainVersion: Int =
    (providers.gradleProperty("javaToolchainVersion").orNull ?: "25").toInt()

java {
    toolchain {
        languageVersion.set(JavaLanguageVersion.of(javaToolchainVersion))
    }
}

tasks.withType<JavaCompile>().configureEach {
    options.release.set(25)
}

intellijPlatform {
    pluginConfiguration {
        id = "com.mortise.idea"
        name = "Mortise"
        version = project.version.toString()
        description = """
            Mortise language support for JetBrains IDEs: file type and syntax highlighting, semantic diagnostics from mortisec, LSP language server integration (diagnostics, hover, completion, navigation, references, rename, formatting, code actions), local symbol completion across the current file, project libraries and the standard library (camel-hump matching, automatic imports), inlay hints, status bar and settings, MCP server and built-in MCP tools
        """.trimIndent()
        changeNotes = """
            <ul>
              <li>本地符号补全：输入 <code>Ma</code> 搜到标准库 <code>Map</code>、<code>IM</code> 驼峰命中 <code>IntHashMap</code>；
                  覆盖当前文件作用域（局部变量 / 形参 / 外层类成员）、工程库单元与标准库，跨单元符号自动补 <code>import</code></li>
              <li>0.2.0：快速文档 / 参数提示 / 本地跳转 / 结构视图 / 查找引用 / 重命名 / 优化导入 / 原生格式化 / 工具链校验 / 新建项目</li>
              <li>0.1.0：文件类型与语法高亮、LSP 语言服务器接入、编译器诊断、动作与设置页、MCP 服务器与内置 MCP 工具</li>
            </ul>
        """.trimIndent()
        vendor {
            name = "mortise"
            url = "https://github.com/mortise-lang/mortise"
        }
        ideaVersion {
            sinceBuild = providers.gradleProperty("pluginSinceBuild").get()
            untilBuild = provider { null }
        }
    }
    buildSearchableOptions.set(false)
}

/*
 * Node 运行时负载：随插件分发的 LSP / MCP 服务器
 * 来源是仓库同级 vscode-mortise/src，清单见 runtime/manifest.txt
 * 构建期复制到 resources/mortise-runtime，插件运行期解包到系统缓存目录
 */
val manifestFile = layout.projectDirectory.file("runtime/manifest.txt")
val runtimeEntries = manifestFile.asFile.readLines()
    .map(String::trim)
    .filter { it.isNotEmpty() && !it.startsWith("#") }
val srcEntries = runtimeEntries.filter { it.startsWith("src/") }.map { it.removePrefix("src/") }
val localEntries = runtimeEntries.filterNot { it.startsWith("src/") }
val runtimeTargetDir = layout.buildDirectory.dir("generated/runtime-resources")

val syncNodeRuntime by tasks.registering(Sync::class) {
    into(runtimeTargetDir)
    from(layout.projectDirectory.dir("../vscode-mortise/src")) {
        include(srcEntries)
        into("mortise-runtime/src")
    }
    from(layout.projectDirectory.dir("runtime")) {
        include(localEntries)
        include("manifest.txt")
        into("mortise-runtime")
    }
    from(layout.projectDirectory.file("../LICENSE")) {
        into("mortise-runtime")
    }
    from(layout.projectDirectory.file("../NOTICE")) {
        into("mortise-runtime")
    }
}

sourceSets {
    main {
        resources {
            srcDir(runtimeTargetDir)
        }
    }
}

tasks.named("processResources") {
    dependsOn(syncNodeRuntime)
}

/*
 * 开发期自检类不下发：McpToolManifest / McpToolCalls 只被 tools/check-mcp.mjs 直接 javac 编译使用
 * 三个任务都要排除：jar 产 base、instrumentedJar 产插桩副本、composedJar 产最终产物
 */
val devOnlyClasses = listOf(
    "com/mortise/idea/mcp/McpToolManifest*.class",
    "com/mortise/idea/mcp/McpToolCalls*.class",
)
tasks.named<Jar>("jar") { exclude(devOnlyClasses) }
/* instrumentedJar / composedJar 不是 Jar 子类，按 AbstractArchiveTask 排除 */
tasks.withType<org.gradle.api.tasks.bundling.AbstractArchiveTask>().configureEach {
    if (name == "instrumentedJar" || name == "composedJar") exclude(devOnlyClasses)
}

tasks.withType<JavaCompile>().configureEach {
    options.encoding = "UTF-8"
    options.compilerArgs.addAll(listOf("-Xlint:deprecation", "-Xlint:unchecked"))
}

tasks.test {
    useJUnit()
    /* 冒烟测试需要真实字体环境：headless 下 FontInfo 拿不到 FontRenderContext */
    systemProperty("java.awt.headless", providers.gradleProperty("testHeadless").orNull ?: "false")
    environment("DISPLAY", System.getenv("DISPLAY") ?: ":0")
}

/* 编译自检用：把 IntelliJ 平台编译期 classpath 写到 build/compile-classpath.txt，
 * tools/check-compile.sh 直接用 JBR 的 javac 编译，避免与 Gradle 构建互相抢锁 */
val writeCompileClasspath by tasks.registering {
    val output = layout.buildDirectory.file("compile-classpath.txt")
    val classpath = configurations.named("compileClasspath")
    doLast {
        val file = output.get().asFile
        file.parentFile.mkdirs()
        file.writeText(classpath.get().files.joinToString(File.pathSeparator) { it.absolutePath })
        logger.lifecycle("compile classpath: " + file.absolutePath)
    }
}
