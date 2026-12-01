cmake_minimum_required(VERSION 3.20)
project(dunlin_persistent_shell LANGUAGES C)

add_library(dunlin_persistent_shell STATIC session.c)
target_include_directories(dunlin_persistent_shell PUBLIC ../../include)
target_compile_features(dunlin_persistent_shell PUBLIC c_std_11)
