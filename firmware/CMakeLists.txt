cmake_minimum_required(VERSION 3.16)
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
# So os componentes que main precisa (e as dependencias deles): imagem menor, sem a pilha de Wi-Fi do app.
set(COMPONENTS main)
project(relogiobt)
