// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "../core.hpp"
#include <QTemporaryDir>
#include <QFile>
#include <QStringList>

// File discovery only. Empty files make these checks independent of codecs.
inline QString checkSequenceDiscovery(){
    using owl::desktop::discover;
    const auto active=[]{return true;};
    struct Example {
        QStringList names;
        QString selected;
        std::vector<long long> expected;
        size_t index=0;
    };
    const Example cases[]={
        {{"shot_0001_.png","shot_0004_.png","shot_0002_.png"}, {},{1,2,4}},
        {{"测试 01 (10).jpg","测试 01 (2).JPG","测试 01 (1).jpg"}, "测试 01 (2).JPG",{1,2,10},1},
        {{"001_A.png","001_B.png","003_A.png","009_B.png"},"003_A.png",{1,3},1},
        {{"s_1_v002.png","s_2_v002.png","s_1_v003.png"}, "s_1_v002.png",{1,2}},
        {{"test_0999_x.jpeg","test_1000_x.jpeg","test_1001_x.jpeg"}, {},{999,1000,1001}},
        {{"img.-002.exr","img.0000.exr","img.0002.exr"}, {},{-2,0,2}},
        {{"shot_v001_1001.exr","shot_v001_1002.exr","cover.png"}, {},{1001,1002}},
        {{"a001.png","a002.png","a1.png","a2.png","a3.png"}, "a002.png",{1,2},1},
        {{"foo_001_.png","foo_002_.png","foo_003.png","foo_004.png"}, "foo_002_.png",{1,2},1},
        {{"frame_001_.png","frame_002_.jpg","frame_003_.jpeg"}, {},{0}},
        {{"test_v001.jpg","test_v002.jpg"}, {},{0}},
        {{"a_1920x1080.png","a_1920x1200.png"}, {},{0}},
        {{"s01_02_1920x1080_24fps.jpg","s01_03_1920x1080_24fps.jpg"}, {},{2,3}},
        {{"test_2.png","test_1.png","frame.1001.exr","frame.1002.exr"}, {},{1001,1002}},
        {{"aa_9.png","aa_8.png","bb_3.png","bb_6.png","bb_4.png"}, {},{3,4,6}}
    };
    for(const auto& example:cases){
        QTemporaryDir dir;
        if(!dir.isValid())return "Cannot create fixture directory";
        for(const auto& name:example.names){
            QFile f(dir.filePath(name));
            if(!f.open(QFile::WriteOnly|QFile::NewOnly))return "Cannot create "+name;
        }
        const auto path=(example.selected.isEmpty()?dir.path():dir.filePath(example.selected)).toUtf8().toStdString();
        const auto seq=discover(path,active);
        if(seq.numbers!=example.expected||seq.index!=example.index||seq.files.size()!=seq.numbers.size()||
           seq.gaps!=seq.numbers.back()-seq.numbers.front()+1-static_cast<long long>(seq.files.size())||
           (!example.selected.isEmpty()&&seq.files.at(seq.index)!=path))
            return "Sequence mismatch for "+example.names.join(", ");
        if(!example.selected.isEmpty()&&seq.files.size()>1&&!discover(path,active,true).scanPending)
            return "Missing deferred scan for "+example.selected;
    }
    return {};
}
