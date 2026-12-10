# 예제 — 설치된 패키지 소비자와 같은 방식으로 Sonoryta::Audio 만 링크한다.
foreach(ex IN ITEMS devices play render)
    add_executable(sonoryta_${ex} ${ex}/main.cpp)
    target_link_libraries(sonoryta_${ex} PRIVATE Sonoryta::Audio sonoryta_warnings)
endforeach()
