/*
 * 仓库位置
 *
 * Java toolchain 的登记**不在**这里：Gradle 只在启动早期读
 * `org.gradle.java.installations.paths`，构建脚本里 setProperty 太晚（实测无效）
 * 登记方式见 README「构建与安装」：`tools/gen-config.sh`（写用户级 gradle.properties，推荐）
 * 或 `-Porg.gradle.java.installations.paths=<JDK 目录>` / `JAVA_HOME=<JDK 目录>`
 */
pluginManagement {
    repositories {
        gradlePluginPortal()
        mavenCentral()
    }
}

rootProject.name = "idea-mortise"
