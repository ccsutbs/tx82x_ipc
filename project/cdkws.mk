.PHONY: clean All Project_Title Project_PreBuild Project_Build Project_PostBuild

All: Project_Title Project_PreBuild Project_Build Project_PostBuild

Project_Title:
	@echo "----------Building project:[ txw82xApp - FLASH ]----------"

Project_PreBuild:
	@echo Executing Pre Build commands ...
	@export CDKPath="D:/Program Files/CDK" CDK_VERSION="V2.24.5" CPU="E804DF" ProjectName="txw82xApp" ProjectPath="F:/IPC/TXW82x_FPV-v2.7.0.7-42229_20260430172604/TXW82x_FPV-v2.7.0.7-42229/TXW82x_FPV-v2.7.0.7-42229/project/" && F:/IPC/TXW82x_FPV-v2.7.0.7-42229_20260430172604/TXW82x_FPV-v2.7.0.7-42229/TXW82x_FPV-v2.7.0.7-42229/project/prebuild.sh $<
	@echo Done

Project_Build:
	@make -r -f txw82xApp.mk -j 12 -C  ./ 

Project_PostBuild:
	@echo Executing Post Build commands ...
	@export CDKPath="D:/Program Files/CDK" CDK_VERSION="V2.24.5" CPU="E804DF" ProjectName="txw82xApp" ProjectPath="F:/IPC/TXW82x_FPV-v2.7.0.7-42229_20260430172604/TXW82x_FPV-v2.7.0.7-42229/TXW82x_FPV-v2.7.0.7-42229/project/" && F:/IPC/TXW82x_FPV-v2.7.0.7-42229_20260430172604/TXW82x_FPV-v2.7.0.7-42229/TXW82x_FPV-v2.7.0.7-42229/project/BuildBIN.sh
	@echo Done


clean:
	@echo "----------Cleaning project:[ txw82xApp - FLASH ]----------"

