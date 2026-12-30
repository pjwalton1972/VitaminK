// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Pete Walton
plugins {
    id("com.android.application")
    id("org.jetbrains.kotlin.android")
}

android {
    namespace = "uk.kilobyte.vitamink"
    compileSdk = 36
    defaultConfig {
        applicationId = "uk.kilobyte.vitamink"
        minSdk = 28
        targetSdk = 36
        versionCode = (System.getenv("GITHUB_RUN_NUMBER") ?: "1").toInt()
        versionName = "0.1.$versionCode"
        // 64-bit only: the Vita's whole address space has to fit inside ours.
        ndk { abiFilters += listOf("arm64-v8a", "x86_64") }
        externalNativeBuild {
            cmake {
                arguments += listOf("-DCMAKE_BUILD_TYPE=Release", "-DCMAKE_CXX_FLAGS=-DBUILD_NUMBER=${System.getenv("GITHUB_RUN_NUMBER") ?: "0"}", "-DANDROID_STL=c++_static", "-DANDROID_SUPPORT_FLEXIBLE_PAGE_SIZES=ON")
                System.getenv("BOOST_HEADERS")?.let { arguments += "-DBoost_INCLUDE_DIR=$it" } // dynarmic needs these to build
                targets += "app"
            }
        }
    }
    // One fixed development key, so each build installs over the last and keeps its settings.
    // Not for the stores: a public release needs its own private key.
    signingConfigs {
        create("dev") {
            storeFile = rootProject.file("keystore/vitamink-dev.jks")
            storePassword = "vitamink"
            keyAlias = "vitamink"
            keyPassword = "vitamink"
        }
    }
    // The demo and the self-test, put there by the build workflow; and others' licences.
    sourceSets.getByName("main").assets.srcDirs(rootProject.file("programs"), rootProject.file("notices"))
    buildTypes {
        getByName("release") {
            isMinifyEnabled = false
            signingConfig = signingConfigs.getByName("dev")
        }
    }
    externalNativeBuild {
        cmake {
            path = file("src/main/cpp/CMakeLists.txt")
            version = "3.22.1"
        }
    }
    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_17
        targetCompatibility = JavaVersion.VERSION_17
    }
    kotlinOptions { jvmTarget = "17" }
}
