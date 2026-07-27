function
    sys.wait(20000)
    local taskname="M100P"
    log.info(taskname,"start")
    local uid = 1   -- 串口通道ID（业务数据通道）
    local nid = 1   -- 网络通道ID（仅用于LBS基站查询联网）
    local in1os=nil
    local needup=1
    local lastSendTime=os.time()
    local gpsInterval=10
    local lastLbsTime=os.time()
    local lbsInterval=60  -- 付费定位间隔，单位秒（建议≥60秒，避免超频失败）

    -- 付费基站定位配置
    local lbsPid = "w345G9"
    local lbsPkey = "NGFj8NPdn4WeykZGNMPOR7jhLWOtsDOG"

    PronetStopProRecCh(nid)
    PerSetDo(1,1)

    while true do
        local currentTime=os.time()

        -- ========== 串口下行：指令本地执行 ==========
        local uartr=UartGetRecChAndDel(uid)
        if uartr then
            local j=json.decode(uartr)
            if j and type(j.cmd) == "string" then
                if j.cmd=="on1" then
                    PerSetDo(1,1)
                elseif j.cmd=="off1" then
                    PerSetDo(1,0)
                elseif j.cmd=="reboot" then
                    sys.reboot()
                end
                UartSetSendCh(uid,json.encode{cmd="cmdbck",res=1,In1=PerGetDiById(1)})
            end
        end

        -- DI电平变化检测
        local in1s=PerGetDiById(1)
        if in1s~=in1os then
            in1os=in1s
            needup=1
        end

        -- IO状态变化主动上报串口
        if needup==1 then
            needup=0
            UartSetSendCh(uid,json.encode{In1=in1s,DO1=PerGetDoSta(1)})
        end

        -- GPS定时上报到串口
        if currentTime-lastSendTime>=gpsInterval then
            lastSendTime=currentTime
            if libgnss.isFix() then
                local rmc=libgnss.getRmc(2)
                if rmc and rmc.lng~=0 and rmc.lat~=0 then
                    local updata=string.format("gps:%.6f,%.6f,%.2f",rmc.lng,rmc.lat,rmc.speed or 0)
                    UartSetSendCh(uid,updata)
                end
            end
        end

        -- 付费基站定位定时上报到串口
        if currentTime-lastLbsTime>=lbsInterval then
            lastLbsTime=currentTime
            if 1==PronetGetNetSta(nid) then
                local result, data = airlbs.request({
                    project_id = lbsPid,
                    project_key = lbsPkey,
                    wifi_info = nil,
                    timeout = 60 * 1000
                })
                if result and data and data.lng and data.lat then
                    local csq=mobile.csq() or 0
                    local lbsData=string.format("lbs:%.6f,%.6f,%d",data.lng,data.lat,csq)
                    UartSetSendCh(uid,lbsData)
                else
                    log.info(taskname,"lbs loc fail")
                end
            end
        end

        sys.wait(100)
    end
end